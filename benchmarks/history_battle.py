"""Stress three SIMX partitions and verify exact replay through PostgreSQL outages."""

import argparse
from array import array
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from csv import reader as csv_reader
from dataclasses import dataclass
from datetime import date
from functools import partial
from hashlib import sha256
from http.client import HTTPConnection
import json
import os
from pathlib import Path
from statistics import median
import subprocess
import sys
import tempfile
from threading import Event
from time import monotonic, sleep, time_ns

import psycopg

from benchmark_support import (
    ROOT,
    available_ports,
    launch_postgres,
    managed_process,
    percentile,
    ready,
    rest_command,
    rest_ready,
    start_postgres,
    token,
    wait_for,
    write_credentials,
)

DAY = date(2026, 12, 12)
SYMBOLS = ("ALPHA", "BETA", "GAMMA")
SENDERS = (34, 33, 33)
OFFSETS = (0, 35, 69)
ORDERS_PER_SENDER = 2200
EXPECTED = tuple(senders * ORDERS_PER_SENDER for senders in SENDERS)


def request(port, path, auth=None):
    """Read a JSON response and close the connection."""
    connection = HTTPConnection("127.0.0.1", port, timeout=5)
    try:
        headers = {"Authorization": f"Bearer {auth}"} if auth else {}
        connection.request("GET", path, headers=headers)
        response = connection.getresponse()
        return response.status, json.loads(response.read())
    finally:
        connection.close()


def observer(port, partition, stop):
    """Page one partition through recovery and time every measured fill."""
    expected = EXPECTED[partition]
    cursor, errors = 0, 0
    samples = {}
    path = f"/v1/history/trades?symbol={SYMBOLS[partition]}&trading_date={DAY}&limit=1000"
    connection = HTTPConnection("127.0.0.1", port, timeout=5)
    try:
        while len(samples) < expected and not stop.is_set():
            connection.request("GET", f"{path}&after_seq={cursor}")
            response = connection.getresponse()
            body = response.read()
            observed = time_ns()
            if response.status == 503:
                errors += 1
                assert json.loads(body) == {"detail": "PostgreSQL history is unavailable"}, body
                stop.wait(0.05)
                continue
            assert response.status == 200, (response.status, body[:300])
            trades = json.loads(body)
            for trade in trades:
                assert trade["journal_seq"] > cursor and trade["price_ticks"] == 100
                assert "participant_id" not in trade
                cursor = trade["journal_seq"]
                if trade["trade_id"] > SENDERS[partition]:
                    qty = trade["quantity"]
                    assert 1 <= qty <= expected and qty not in samples
                    assert observed >= trade["event_ns"]
                    samples[qty] = observed - trade["event_ns"]
            if len(trades) < 1000:
                stop.wait(0.02)
    finally:
        connection.close()
    assert len(samples) == expected, (SYMBOLS[partition], len(samples))
    return errors, samples.values()


def query(env, db, statement):
    """Run a reconciliation statement in the runtime schema."""
    with psycopg.connect(
        env["SIMX_HISTORY_DSN"],
        dbname=db,
        autocommit=True,
        options=f"-csearch_path={env['SIMX_TEST_SCHEMA']}",
    ) as conn:
        return conn.execute(statement).fetchall()


def ledger_digest(env):
    """Hash stable row order in each table to detect replay changes."""
    tables = {
        "simx_refdata": {
            "journal_checkpoints": "trading_date, partition_id",
            "sessions": "trading_date, partition_id",
            "contracts": "trading_date, partition_id, instrument_id",
        },
        "simx_marketdata": {
            "trades": "trading_date, partition_id, journal_seq",
            "quotes": "trading_date, partition_id, journal_seq",
            "contract_totals": "trading_date, partition_id, instrument_id",
        },
        "simx_backoffice": {
            "order_events": "trading_date, partition_id, journal_seq",
            "executions": "trading_date, partition_id, journal_seq, side",
            "positions": "trading_date, partition_id, participant_id, instrument_id",
        },
    }
    digests = {}
    for database, queries in tables.items():
        with (
            psycopg.connect(
                env["SIMX_HISTORY_DSN"],
                dbname=database,
                options=f"-csearch_path={env['SIMX_TEST_SCHEMA']}",
            ) as conn,
            conn.cursor() as cursor,
        ):
            for table, order in queries.items():
                digest = sha256()
                with cursor.copy(
                    f"COPY (SELECT * FROM {table} ORDER BY {order}) TO STDOUT"
                ) as copy:
                    for row in copy:
                        digest.update(row)
                digests[table] = digest.hexdigest()
    return digests


@dataclass(frozen=True)
class Setup:
    """Ports and configuration for one isolated battle."""

    work: Path
    config: Path
    env: dict
    order_ports: list[int]
    feed_ports: list[int]
    rest_port: int


def configure(work, bin_dir):
    """Allocate loopback ports and configure distinct symbols and logins."""
    runtime = work / "runtime"
    credentials = work / "credentials"
    write_credentials(credentials, range(1, sum(SENDERS) + len(SENDERS) + 1))
    order_ports = available_ports(2 * len(SENDERS) + 1)
    order_ports, feed_ports, rest_port = order_ports[:3], order_ports[3:6], order_ports[6]
    config = work / "partitions.json"
    config.write_text(
        json.dumps(
            {
                "trading_date": DAY.strftime("%Y%m%d"),
                "runtime_dir": str(runtime),
                "credentials_file": str(credentials),
                "tick_sizes": dict(zip(SYMBOLS, (5, 2, 10))),
                "price_multipliers": dict.fromkeys(SYMBOLS, "0.01"),
                "partitions": [
                    {"partition_id": i, "order_port": order, "feed_port": feed, "symbols": [symbol]}
                    for i, (order, feed, symbol) in enumerate(zip(order_ports, feed_ports, SYMBOLS))
                ],
            }
        ),
        encoding="utf-8",
    )
    from services.history_db import history_schema  # pylint: disable=import-outside-toplevel

    env = {
        **os.environ,
        "SIMX_CONFIG": str(config),
        "SIMX_BIN_DIR": str(bin_dir),
        "SIMX_TEST_SCHEMA": history_schema(runtime),
    }
    return Setup(work, config, env, order_ports, feed_ports, rest_port)


def start_drivers(setup, child, binary, args):
    """Warm up one C++ driver and public subscriber for each partition."""
    drivers = []
    for partition, senders in enumerate(SENDERS):
        slow_reader = ["slow-maker"] if args.slow_reader and partition == 0 else []
        driver = child(
            [
                binary,
                str(setup.order_ports[partition]),
                str(setup.feed_ports[partition]),
                str(senders),
                str(ORDERS_PER_SENDER),
                "1",
                str(partition),
                setup.work / f"{partition}.samples",
                str(OFFSETS[partition]),
                str(args.max_in_flight),
                *slow_reader,
            ],
            stdin=subprocess.PIPE,
        )
        ready(driver, b"ready")
        drivers.append(driver)
    return drivers


def restart_postgres(setup, drivers):
    """Interrupt PostgreSQL during trading and verify REST fails temporarily."""
    sleep(2)
    assert all(driver.poll() is None for driver in drivers), (
        "Trading finished before database fault"
    )
    cluster = setup.work / "pg"
    subprocess.run(
        ["pg_ctl", "-D", cluster, "-m", "immediate", "-w", "stop"],
        check=True,
        stdout=subprocess.DEVNULL,
    )
    stopped = time_ns()
    assert request(setup.rest_port, "/v1/contracts")[0] == 503
    assert request(setup.rest_port, "/v1/accounts/me", token(2))[0] == 503
    sleep(3)
    restarting = time_ns()
    launch_postgres(setup.work)
    return stopped, restarting


def checkpoint_count(env):
    """Return the committed journal ordinal sum across all three partitions."""
    return query(
        env, "simx_refdata", "SELECT COALESCE(SUM(record_count),0) FROM journal_checkpoints"
    )[0][0]


def collect_driver_statistics(work, drivers):
    """Check the completed drivers and save their per-partition statistics."""
    for partition, driver in enumerate(drivers):
        stdout, _ = driver.communicate(timeout=90)
        assert driver.returncode == 0, driver.returncode
        (work / f"{partition}.csv").write_bytes(stdout)


def run_orders(setup, drivers, ingester, start_ingester):
    """Exercise both outages while observers measure visibility and catch-up."""
    stop = Event()
    with ThreadPoolExecutor(max_workers=len(SENDERS)) as pool:
        readers = [pool.submit(observer, setup.rest_port, i, stop) for i in range(len(SENDERS))]
        try:
            for driver in drivers:
                driver.stdin.write(b"\n")
                driver.stdin.close()
                driver.stdin = None
            database_fault = restart_postgres(setup, drivers)
            previous = checkpoint_count(setup.env)
            wait_for(lambda: checkpoint_count(setup.env) > previous, "Ingestion did not resume")
            ingester.kill()
            ingester.wait(10)
            stopped = time_ns()
            assert all(driver.poll() is None for driver in drivers), (
                "Trading finished before ingester fault"
            )
            sleep(1.5)
            restarting = time_ns()
            recovered = start_ingester()
            collect_driver_statistics(setup.work, drivers)
            observed = [reader.result(timeout=150) for reader in readers]
            return recovered, observed, (database_fault, (stopped, restarting)), time_ns()
        finally:
            stop.set()


def read_reply_samples(work):
    """Read the appended wall-clock reply epochs from each C++ driver."""
    latencies, epochs, starts, finishes = [], [], [], []
    for partition, count in enumerate(EXPECTED):
        samples = array("Q")
        samples.frombytes((work / f"{partition}.samples").read_bytes())
        assert len(samples) == 2 * count + 2
        starts.append(samples[0])
        finishes.append(samples[1])
        latencies.extend(samples[2 : count + 2])
        epochs.extend(samples[count + 2 :])
    return latencies, epochs, min(starts), max(finishes)


def summarize(setup, observations, faults, rest_done):
    """Report private reply, REST visibility and fault-window measurements."""
    latencies, epochs, start, finish = read_reply_samples(setup.work)
    delays = [delay for _, samples in observations for delay in samples]
    result = {
        "participants_by_symbol": dict(zip(SYMBOLS, SENDERS)),
        "measured_replies": len(latencies),
        "public_trades_verified": len(latencies),
        "public_quotes_verified": len(latencies),
        "measured_rest_fills": len(delays),
        "orders_per_second": len(latencies) * 1e9 / (finish - start),
        "reply_p50_us": median(latencies) / 1e3,
        "reply_p99_us": percentile(latencies, 99) / 1e3,
        "rest_503": sum(errors for errors, _ in observations),
        "rest_fill_p50_ms": median(delays) / 1e6,
        "rest_fill_p99_ms": percentile(delays, 99) / 1e6,
        "seconds_after_last_reply_to_rest_catchup": (rest_done - max(epochs)) / 1e9,
    }
    for name, (stopped, restarted) in zip(("pg", "ingester"), faults):
        replies = [delay for delay, stamp in zip(latencies, epochs) if stopped <= stamp < restarted]
        assert replies, f"No private replies during {name} outage"
        result[f"{name}_offline_seconds"] = (restarted - stopped) / 1e9
        result[f"{name}_offline_replies"] = len(replies)
    return result


def summarize_drivers(work, slow_reader):
    """Report the per-partition reply percentiles and the slow reader's lag."""
    reports = []
    for partition in range(len(SENDERS)):
        with (work / f"{partition}.csv").open(encoding="ascii") as source:
            reports.append({metric: fields for metric, *fields in csv_reader(source)})
    result = {
        "reply_by_symbol": {
            symbol: {
                "p50_us": int(report["order_to_reply"][1]) / 1e3,
                "p99_us": int(report["order_to_reply"][2]) / 1e3,
                "orders_per_second": float(report["throughput"][-1]),
            }
            for symbol, report in zip(SYMBOLS, reports)
        }
    }
    if slow_reader:
        count, p50, p99, _p999, max_delay, *_ = reports[0]["slow_maker_fill_delivery"]
        assert int(count) == EXPECTED[0]
        assert "slow_maker_fill_delivery" not in reports[1]
        assert "slow_maker_fill_delivery" not in reports[2]
        result["slow_maker"] = {
            "symbol": SYMBOLS[0],
            "fills": int(count),
            "pauses": int(reports[0]["slow_maker_pauses"][0]),
            "p50_ms": int(p50) / 1e6,
            "p99_ms": int(p99) / 1e6,
            "max_ms": int(max_delay) / 1e6,
        }
    return result


def verify_ledgers(setup):
    """Reconcile public trades, private executions and account positions."""
    market = partial(query, setup.env, "simx_marketdata")
    backoffice = partial(query, setup.env, "simx_backoffice")
    expected_fills = [count + senders for count, senders in zip(EXPECTED, SENDERS)]
    volumes = [count * (count + 1) // 2 + senders for count, senders in zip(EXPECTED, SENDERS)]
    trades = market(
        "SELECT partition_id, count(*), count(DISTINCT trade_id), sum(quantity) "
        "FROM trades GROUP BY partition_id ORDER BY partition_id"
    )
    assert trades == [(i, fills, fills, volumes[i]) for i, fills in enumerate(expected_fills)]
    for read, table, counts in (
        (market, "quotes", [fills + 1 for fills in expected_fills]),
        (backoffice, "executions", [2 * fills for fills in expected_fills]),
        (backoffice, "order_events", [fills + 1 for fills in expected_fills]),
    ):
        assert read(
            f"SELECT partition_id, count(*) FROM {table} "
            "GROUP BY partition_id ORDER BY partition_id"
        ) == list(enumerate(counts))
    assert backoffice(
        "SELECT partition_id, sum(bought_quantity), sum(sold_quantity) "
        "FROM positions GROUP BY partition_id ORDER BY partition_id"
    ) == [(i, volume, volume) for i, volume in enumerate(volumes)]
    per_client = ORDERS_PER_SENDER * (ORDERS_PER_SENDER + 1) // 2 + 1
    for symbol, offset in zip(SYMBOLS, OFFSETS):
        status, account = request(setup.rest_port, "/v1/accounts/me", token(offset + 2))
        assert status == 200 and account["participant_id"] == offset + 2
        assert [(row["symbol"], row["net_quantity"]) for row in account["positions"]] == [
            (symbol, per_client)
        ]
    assert request(setup.rest_port, "/v1/accounts/me", "a0" * 32)[0] == 401
    return {
        "private_executions": 2 * sum(expected_fills),
        "order_events": sum(expected_fills) + len(SENDERS),
    }


def verify_replay(setup, recovered, launcher):
    """Close the workers and replay all journal records against committed history."""
    launcher.terminate()
    assert launcher.wait(timeout=12) == 0
    wait_for(
        lambda: (
            query(
                setup.env,
                "simx_refdata",
                "SELECT count(*) FROM sessions WHERE closed_ns IS NOT NULL",
            )[0][0]
            == len(SENDERS)
        ),
        "Missing clean-close records",
    )
    recovered.terminate()
    assert recovered.wait(timeout=12) == 0
    before = ledger_digest(setup.env)
    rewound = query(
        setup.env,
        "simx_refdata",
        "UPDATE journal_checkpoints SET record_count=0 RETURNING partition_id",
    )
    assert sorted(rewound) == [(i,) for i in range(len(SENDERS))]
    started = monotonic()
    subprocess.run(
        [sys.executable, "-m", "services.history", setup.config, "--once"],
        cwd=ROOT,
        env=setup.env,
        check=True,
        timeout=150,
    )
    elapsed = monotonic() - started
    assert ledger_digest(setup.env) == before, "Replay changed committed history"
    return {
        "checkpoint_replay_seconds": elapsed,
        "replay_table_sha256": before,
        "trade_history_replay_exact": True,
        **verify_ledgers(setup),
    }


def run(bin_dir, args):
    """Run a battle in a disposable local PostgreSQL cluster."""
    with ExitStack() as cleanup:
        setup = configure(
            Path(
                cleanup.enter_context(
                    tempfile.TemporaryDirectory(prefix="simx-battle-", dir="/tmp")
                )
            ),
            bin_dir,
        )
        start_postgres(setup.work, setup.env, cleanup, setup.config)
        child = partial(managed_process, cleanup, cwd=ROOT, env=setup.env)

        def start_ingester():
            return child([sys.executable, "-m", "services.history", setup.config])

        ingester = start_ingester()
        child(rest_command(setup.rest_port))
        launcher = child(
            [
                sys.executable,
                "-m",
                "services.run_partitions",
                setup.config,
                "--gateway-workers",
                str(args.gateway_workers),
            ]
        )
        ready(launcher, b"Matching gateway ready")
        wait_for(lambda: rest_ready(setup.rest_port, len(SENDERS)), "REST partitions did not open")
        status, routes = request(setup.rest_port, "/v1/partitions")
        assert status == 200
        assert [(row["partition_id"], row["symbols"]) for row in routes] == [
            (i, [symbol]) for i, symbol in enumerate(SYMBOLS)
        ]
        assert request(setup.rest_port, "/v1/accounts/me")[0] == 401
        drivers = start_drivers(setup, child, bin_dir / "benchmarks/full_partition", args)
        recovered, observed, faults, rest_done = run_orders(
            setup, drivers, ingester, start_ingester
        )
        return {
            "gateway_workers": args.gateway_workers,
            "max_in_flight": args.max_in_flight,
            **summarize(setup, observed, faults, rest_done),
            **summarize_drivers(setup.work, args.slow_reader),
            **verify_replay(setup, recovered, launcher),
        }


def main():
    """Run one or more trials and print one JSON object per trial."""
    # Direct script execution starts with benchmarks/ on the module path.
    sys.path.insert(0, str(ROOT))
    from services.run_partitions import add_gateway_worker_arguments  # pylint: disable=import-outside-toplevel

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bin_dir", type=Path, nargs="?", default=ROOT / "bin")
    parser.add_argument("--trials", type=int, default=1)
    parser.add_argument(
        "--max-in-flight",
        type=int,
        default=1,
        help="Maximum outstanding orders per trading connection",
    )
    parser.add_argument(
        "--slow-reader",
        action="store_true",
        help="Pause the ALPHA maker's private reads for 100 ms every 1,024 fills",
    )
    add_gateway_worker_arguments(parser)
    args = parser.parse_args()
    if not __debug__:
        parser.error("Run without Python optimization so validation assertions are enabled")
    if args.trials < 1:
        parser.error("--trials must be positive")
    if not 1 <= args.max_in_flight <= 64:
        parser.error("--max-in-flight must be between 1 and 64")
    bin_dir = args.bin_dir.resolve()
    for trial in range(1, args.trials + 1):
        print(json.dumps({"trial": trial, **run(bin_dir, args)}), flush=True)


if __name__ == "__main__":
    main()
