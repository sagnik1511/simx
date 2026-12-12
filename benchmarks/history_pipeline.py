"""Benchmark configured partitions against a disposable PostgreSQL history stack."""

import argparse
from array import array
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import csv
from datetime import date
from http.client import HTTPConnection
import json
import os
from pathlib import Path
import socket
from statistics import median
import subprocess
import sys
import tempfile
from threading import Event
from time import monotonic, sleep, time_ns

from benchmark_support import launch_postgres, managed_process, rest_command, write_credentials
from full_partition import ready

ROOT = Path(__file__).resolve().parents[1]
MODES = ("off", "journal", "postgres")
SYMBOLS = ("ALPHA", "BETA")


def available_ports(count):
    """Reserve distinct loopback ports long enough to discover their numbers."""
    with ExitStack() as sockets:
        ports = []
        for _ in range(count):
            reservation = sockets.enter_context(socket.socket())
            reservation.bind(("127.0.0.1", 0))
            ports.append(reservation.getsockname()[1])
        return ports


def wait_for(check, message, timeout=20):
    """Poll a readiness condition until it succeeds or the deadline expires."""
    deadline = monotonic() + timeout
    while monotonic() < deadline:
        if check():
            return
        sleep(0.025)
    raise RuntimeError(message)


def start_postgres(work, env, cleanup, config=None):
    """Provision disposable history databases on a private Unix socket."""
    cluster = work / "pg"
    subprocess.run(
        ["initdb", "-D", cluster, "-A", "trust", "--no-locale", "--encoding=UTF8"],
        check=True,
        stdout=subprocess.DEVNULL,
    )
    launch_postgres(work)
    cleanup.callback(
        subprocess.run,
        ["pg_ctl", "-D", cluster, "-m", "fast", "-w", "stop"],
        check=True,
        stdout=subprocess.DEVNULL,
    )
    for name in ("simx_refdata", "simx_backoffice", "simx_marketdata"):
        subprocess.run(["createdb", "--host", work, name], check=True)
    env["SIMX_HISTORY_DSN"] = f"host={work} dbname=postgres"
    command = [sys.executable, "-m", "services.history", "--init"]
    if config is not None:
        command.append(str(config))
    subprocess.run(command, cwd=ROOT, env=env, check=True)


def probe_rest(port, path, *, warmup_count, count, period, stop):  # pylint: disable=too-many-arguments
    """Measure fill visibility through paginated trade history."""
    cursor = 0
    visibility = {}
    connection = HTTPConnection("127.0.0.1", port, timeout=5)
    try:
        while len(visibility) < count and not stop.is_set():
            connection.request("GET", f"{path}&after_seq={cursor}")
            reply = connection.getresponse()
            body = reply.read()
            received = time_ns()
            if reply.status != 200:
                raise RuntimeError(f"Trade history returned HTTP {reply.status}: {body[:300]!r}")
            trades = json.loads(body)
            for trade in trades:
                if trade["journal_seq"] <= cursor:
                    raise RuntimeError("REST returned a duplicate or out-of-order journal sequence")
                cursor = trade["journal_seq"]
                if trade["trade_id"] <= warmup_count:
                    continue
                quantity = trade["quantity"]
                if (
                    quantity in visibility
                    or not 1 <= quantity <= count
                    or received < trade["event_ns"]
                    or trade["price_ticks"] != 100
                ):
                    raise RuntimeError(f"Unexpected REST trade at {path}: {trade}")
                visibility[quantity] = received - trade["event_ns"]
            if len(trades) < 1000:
                stop.wait(period)
    finally:
        connection.close()
    if len(visibility) != count:
        raise RuntimeError(f"REST returned only {len(visibility)} of {count} fills at {path}")
    return visibility.values()


def rest_ready(port, partitions):
    """Check that REST reports the expected number of open contracts."""
    connection = HTTPConnection("127.0.0.1", port, timeout=2)
    try:
        connection.request("GET", "/v1/contracts")
        response = connection.getresponse()
        payload = response.read()
        return (
            response.status == 200
            and sum(row["session_state"] == "open" for row in json.loads(payload)) == partitions
        )
    except OSError:
        return False
    finally:
        connection.close()


def percentile(values, percent):
    """Select the requested percentile using the benchmark's lower-rank convention."""
    return sorted(values)[(len(values) - 1) * percent // 100]


# The trial owns the ordered startup, measurement and drain of the same processes.
# pylint: disable-next=too-many-locals,too-many-statements,too-many-branches
def run(args, partitions, senders, mode):
    """Measure one workload with history off, journal only, or PostgreSQL enabled."""
    with (
        tempfile.TemporaryDirectory(prefix="simx-hbench-", dir="/tmp") as temporary,
        ExitStack() as cleanup,
    ):
        work = Path(temporary)
        day = date(2026, 12, 12)
        trading_date = day.strftime("%Y%m%d")
        runtime = work / "runtime"
        credentials = work / "credentials"
        config = work / "partitions.json"
        ports = available_ports(partitions * 2 + 1)
        orders, feeds, rest_port = ports[:partitions], ports[partitions:-1], ports[-1]
        participants = range(1, senders + 2)
        write_credentials(credentials, participants)
        config.write_text(
            json.dumps(
                {
                    "trading_date": trading_date,
                    "runtime_dir": str(runtime),
                    "credentials_file": str(credentials),
                    "partitions": [
                        {
                            "partition_id": i,
                            "order_port": orders[i],
                            "feed_port": feeds[i],
                            "symbols": [SYMBOLS[i]],
                        }
                        for i in range(partitions)
                    ],
                }
            )
        )
        env = {**os.environ, "SIMX_CONFIG": str(config), "SIMX_BIN_DIR": str(args.bin_dir)}

        def child(command, stdin=None):
            return managed_process(cleanup, command, cwd=ROOT, env=env, stdin=stdin)

        if mode == "postgres":
            start_postgres(work, env, cleanup, config)
            child([sys.executable, "-m", "services.history", config])
            child(rest_command(rest_port))

        workers, distributors, gateways, drivers = [], [], [], []
        for i in range(partitions):
            directory = runtime / str(i)
            directory.mkdir(parents=True)
            ingress, replies, market = [work / f"{i}.{suffix}" for suffix in ("in", "out", "md")]
            worker = child(
                [
                    args.bin_dir / "matching-gateway",
                    "run-partition",
                    ingress,
                    replies,
                    trading_date,
                    directory / "ltp",
                    market,
                    directory / f"{trading_date}.snapshot",
                    str(i),
                    ",".join(map(str, participants)),
                    *(["--no-journal"] if mode == "off" else []),
                ]
            )
            workers.append(worker)
            ready(worker, b"Matching gateway ready")
            publisher = child(
                [args.bin_dir / "market-data-distributor", market, str(feeds[i]), str(i)]
            )
            distributors.append(publisher)
            ready(publisher, b"Market data listening")
            gateway = child(
                [
                    args.bin_dir / "order-transport",
                    "gateway",
                    ingress,
                    str(orders[i]),
                    credentials,
                    replies,
                ]
            )
            gateways.append(gateway)
            ready(gateway, b"Listening")
            driver = child(
                [
                    args.bin_dir / "benchmarks/full_partition",
                    str(orders[i]),
                    str(feeds[i]),
                    str(senders),
                    str(args.orders),
                    "1",
                    str(i),
                    work / f"{i}.samples",
                ],
                stdin=subprocess.PIPE,
            )
            drivers.append(driver)
            ready(driver, b"ready")

        stop = Event()
        with ThreadPoolExecutor(max_workers=partitions) as pool:
            futures = []
            try:
                if mode == "postgres":
                    wait_for(
                        lambda: rest_ready(rest_port, partitions),
                        "REST did not see open partitions",
                    )
                    futures = [
                        pool.submit(
                            probe_rest,
                            rest_port,
                            f"/v1/history/trades?symbol={SYMBOLS[i]}&trading_date={day}&limit=1000",
                            warmup_count=senders,
                            count=args.orders * senders,
                            period=args.poll_ms / 1000,
                            stop=stop,
                        )
                        for i in range(partitions)
                    ]
                for driver in drivers:
                    driver.stdin.write(b"\n")
                    driver.stdin.close()
                    driver.stdin = None
                for driver in drivers:
                    driver.communicate(timeout=args.timeout)
                    if driver.returncode:
                        raise RuntimeError(f"Benchmark driver exited {driver.returncode}")
                visible = [delay for future in futures for delay in future.result(args.timeout)]
            finally:
                stop.set()

        reply, starts, finishes = [], [], []
        for i in range(partitions):
            samples = array("Q")
            samples.frombytes((work / f"{i}.samples").read_bytes())
            if len(samples) != args.orders * senders + 2:
                raise RuntimeError("Missing private reply samples")
            starts.append(samples[0])
            finishes.append(samples[1])
            reply.extend(samples[2:])

        for gateway in gateways:
            gateway.terminate()
        for worker in workers + distributors:
            if worker.wait(timeout=10):
                raise RuntimeError(f"{worker.args[0]} did not close cleanly")
        if mode == "off" and any(runtime.glob("*/*.journal")):
            raise RuntimeError("The history-disabled baseline unexpectedly wrote a journal")

        return (
            len(reply),
            percentile(reply, 99) / 1000,
            len(reply) * 1e9 / (max(finishes) - min(starts)),
            len(visible),
            median(visible) / 1e6 if visible else None,
            percentile(visible, 99) / 1e6 if visible else None,
        )


def main():
    """Alternate requested workloads and history modes and emit CSV results."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bin_dir", type=Path)
    parser.add_argument(
        "--workloads",
        nargs="+",
        default=["1x1", "2x4"],
        help="Partition count x senders per partition",
    )
    parser.add_argument("--orders", default=4000, type=int, help="Measured orders per sender")
    parser.add_argument("--trials", default=6, type=int)
    parser.add_argument("--poll-ms", default=20, type=float, help="REST delay after a short page")
    parser.add_argument("--timeout", default=60, type=float)
    args = parser.parse_args()
    args.bin_dir = args.bin_dir.resolve()
    workloads = [tuple(map(int, value.split("x"))) for value in args.workloads]
    if (
        not all(
            len(load) == 2 and 1 <= load[0] <= len(SYMBOLS) and 1 <= load[1] <= 64
            for load in workloads
        )
        or not 1 <= args.orders <= 250000
        or min(args.trials, args.poll_ms, args.timeout) <= 0
    ):
        parser.error("Invalid workload count, order count, poll period, or timeout")

    output = csv.writer(sys.stdout)
    output.writerow(
        (
            "trial",
            "partitions",
            "senders_per_partition",
            "mode",
            "orders",
            "reply_p99_us",
            "orders_per_second",
            "rest_fills",
            "rest_p50_ms",
            "rest_p99_ms",
        )
    )
    sys.stdout.flush()
    for trial in range(args.trials):
        for partitions, senders in workloads if trial % 2 == 0 else reversed(workloads):
            modes = MODES[trial % len(MODES) :] + MODES[: trial % len(MODES)]
            if trial >= 3:
                modes = modes[::-1]
            for mode in modes:
                output.writerow(
                    (trial + 1, partitions, senders, mode, *run(args, partitions, senders, mode))
                )
                sys.stdout.flush()


if __name__ == "__main__":
    main()
