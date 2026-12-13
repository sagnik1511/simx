"""Compare live single-loop and sharded gateways with paced mixed order traffic."""

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import csv
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
from time import monotonic

from benchmark_support import (
    ROOT,
    available_ports,
    managed_process,
    ready,
    write_credentials,
)


SYMBOLS = ("ALPHA", "BETA", "GAMMA", "DELTA")
FRAMES = {
    kind: struct.Struct(fmt)
    for kind, fmt in enumerate(("!QQHQQ", "!QQH4Q", "!Q", "!QQH4Q", "!Q", "!QQ"), 1)
}


def receive(stream):
    """Decode one public frame, rejecting truncated or unknown messages."""
    kind = stream.read(1)
    if not kind or kind[0] not in FRAMES:
        raise RuntimeError(f"Unexpected public feed type: {kind!r}")
    frame = FRAMES[kind[0]]
    payload = stream.read(frame.size)
    if len(payload) != frame.size:
        raise RuntimeError("Truncated public feed frame")
    return kind[0], frame.unpack(payload)


def snapshot(stream):
    """Read the initial snapshot before sending any orders."""
    kind, fields = receive(stream)
    if kind != 3:
        raise RuntimeError("Expected a public snapshot")
    sequence = fields[0]
    symbols = set()
    for _ in SYMBOLS:
        kind, fields = receive(stream)
        if kind != 4 or fields[0] != sequence:
            raise RuntimeError("Invalid public snapshot quote")
        symbols.add(fields[2])
    if symbols != set(range(len(SYMBOLS))) or receive(stream) != (5, (sequence,)):
        raise RuntimeError("Incomplete public snapshot")
    return sequence


def check_feed(stream, sequence, clients, cycles):
    """Verify public sequencing through the last expected one-lot trade."""
    expected = Counter(
        (client + cycle) % len(SYMBOLS) for client in range(clients) for cycle in range(cycles)
    )
    counts = Counter()
    for _ in range(sum(expected.values()) * 5 + len(SYMBOLS)):
        kind, fields = receive(stream)
        sequence += 1
        if kind not in (1, 2) or fields[0] != sequence or not 0 <= fields[2] < len(SYMBOLS):
            raise RuntimeError(f"Public feed sequence gap or unexpected frame: {kind}, {fields}")
        if kind == 1:
            if fields[3:] != (100, 1):
                raise RuntimeError(f"Unexpected public trade: {fields}")
            counts[fields[2]] += 1
            if counts[fields[2]] > expected[fields[2]]:
                raise RuntimeError(f"Extra public trade for symbol {fields[2]}")
            if counts == expected:
                return
    raise RuntimeError("Expected public trades did not arrive")


def service_pids(parent, gateway):
    """Find the three partition services spawned by the production launcher."""
    rows = subprocess.check_output(["ps", "-Ao", "ppid=,pid=,comm="], text=True)
    children = {}
    for row in rows.splitlines():
        ppid, pid, command = row.split(maxsplit=2)
        if int(ppid) == parent:
            executable = Path(f"/proc/{pid}/exe")
            name = executable.resolve().name if executable.exists() else Path(command).name
            children[name] = pid
    return {
        label: children[name]
        for label, name in (
            ("gateway", gateway),
            ("matching", "matching-gateway"),
            ("public", "market-data-distributor"),
        )
    }


def process_seconds(pids):
    """Read cumulative process CPU time, including all worker threads."""
    if sys.platform.startswith("linux"):
        ticks = os.sysconf("SC_CLK_TCK")
        seconds = {}
        for pid in pids:
            fields = (
                Path(f"/proc/{pid}/stat").read_text(encoding="ascii").rpartition(")")[2].split()
            )
            seconds[pid] = (int(fields[11]) + int(fields[12])) / ticks
        return seconds

    rows = subprocess.check_output(["ps", "-p", ",".join(pids), "-o", "pid=,time="], text=True)
    return {
        pid: sum(float(part) * 60**place for place, part in enumerate(reversed(cpu.split(":"))))
        for pid, cpu in (row.split() for row in rows.splitlines())
    }


def start_partition(cleanup, directory, bin_dir, clients, mode):
    """Start a disposable partition with four books and journal writes."""
    ports = available_ports(2)
    order_port, feed_port = ports[0], ports[1]
    write_credentials(directory / "credentials", range(1, clients + 2))
    config = directory / "partition.json"
    config.write_text(
        json.dumps(
            {
                "trading_date": "20261213",
                "runtime_dir": "runtime",
                "credentials_file": "credentials",
                "partitions": [
                    {
                        "partition_id": 0,
                        "order_port": order_port,
                        "feed_port": feed_port,
                        "symbols": SYMBOLS,
                    }
                ],
            }
        ),
        encoding="ascii",
    )
    env = dict(os.environ, SIMX_BIN_DIR=str(bin_dir))
    command = [sys.executable, "-B", "-m", "services.run_partitions"]
    if mode == "sharded":
        command.append("--sharded-gateway")
    launcher = managed_process(cleanup, [*command, config], cwd=ROOT, env=env)
    for line in (
        b"Matching gateway ready",
        b"Market data listening",
        b"Listening on",
        b"Partition 0 ready",
    ):
        ready(launcher, line)
    return launcher, order_port, feed_port


def measure_driver(cleanup, args, workload, pids):
    """Measure client replies and service CPU over the same active trial."""
    driver = managed_process(
        cleanup,
        [args.bin_dir / "benchmarks/paced_mixed", *map(str, workload)],
        cwd=ROOT,
        env=os.environ,
        stdin=subprocess.PIPE,
    )
    ready(driver, b"ready")
    before = process_seconds(pids.values())
    start = monotonic()
    summary, _ = driver.communicate(input=b"\n", timeout=args.seconds * 4 + 15)
    elapsed = monotonic() - start
    after = process_seconds(pids.values())
    if driver.returncode:
        raise RuntimeError(f"Mixed driver exited with code {driver.returncode}")
    result = next(csv.DictReader(summary.decode("ascii").splitlines()))
    return {
        **{
            key: float(value) if key == "orders_per_second" else int(value)
            for key, value in result.items()
        },
        **{
            f"{label}_cpu_pct": round(100 * (after[pid] - before[pid]) / elapsed, 2)
            for label, pid in pids.items()
        },
    }


def run(args, clients, rate, mode, trial):  # pylint: disable=too-many-locals
    """Run one timed workload and verify both the private and public results."""
    cycles = args.seconds * rate // (clients * 4)
    with ExitStack() as cleanup:
        directory = Path(cleanup.enter_context(tempfile.TemporaryDirectory(dir="/tmp")))
        launcher, order_port, feed_port = start_partition(
            cleanup, directory, args.bin_dir, clients, mode
        )
        gateway = "order-transport-sharded" if mode == "sharded" else "order-transport"
        pids = service_pids(launcher.pid, gateway)
        reader = cleanup.enter_context(ThreadPoolExecutor(max_workers=1))
        connection = cleanup.enter_context(socket.create_connection(("127.0.0.1", feed_port), 10))
        stream = cleanup.enter_context(connection.makefile("rb"))
        sequence = snapshot(stream)
        feed = reader.submit(check_feed, stream, sequence, clients, cycles)
        cleanup.callback(connection.shutdown, socket.SHUT_RDWR)
        metrics = measure_driver(cleanup, args, (order_port, clients, cycles, rate), pids)
        feed.result(timeout=15)
        if metrics["orders"] != clients * cycles * 4:
            raise RuntimeError("Unexpected private reply count")
        return {
            "clients": clients,
            "offered_rate": rate,
            "mode": mode,
            "trial": trial,
            "cycles_per_client": cycles,
            **metrics,
        }


def main():
    """Alternate the order of the paired gateway trials and emit JSON lines."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bin_dir", type=lambda name: Path(name).resolve())
    parser.add_argument("--clients", type=int, nargs="+", default=[34, 64])
    parser.add_argument("--rates", type=int, nargs="+", default=[10000, 20000])
    parser.add_argument("--seconds", type=int, default=4)
    parser.add_argument("--trials", type=int, default=3)
    args = parser.parse_args()
    if (
        args.seconds < 1
        or args.trials < 1
        or any(
            not 1 <= clients <= 64
            or not 1 <= rate <= 100000
            or not 1 <= args.seconds * rate // (clients * 4) <= 25000
            for clients in args.clients
            for rate in args.rates
        )
    ):
        parser.error(
            "Require positive trials, 1–64 clients, 1–100,000 orders/s and 1–25,000 cycles"
        )

    for clients in args.clients:
        for rate in args.rates:
            for trial in range(1, args.trials + 1):
                modes = ("default", "sharded") if trial % 2 else ("sharded", "default")
                for mode in modes:
                    print(json.dumps(run(args, clients, rate, mode, trial)), flush=True)


if __name__ == "__main__":
    main()
