"""Validate partition discovery, native fills and private account REST end to end."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, contextmanager
from datetime import date as trading_date
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
import unittest
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen

from psycopg.errors import CheckViolation

from market_data import receive
from matching_gateway import frame, login, tcp_result

from services.config import bin_path, load_config
from services.history import FORMAT, HEADER, RECORD, SCHEMAS, Ingester, init_tables
from services.history_db import BACKOFFICE, REFDATA, connect, history_schema
from services.native import NativeSnapshots


def reserve_ports(count: int) -> list[int]:
    """Find distinct available loopback ports for the test services."""
    with ExitStack() as sockets:
        reservations = [sockets.enter_context(socket.socket()) for _ in range(count)]
        for reservation in reservations:
            reservation.bind(("127.0.0.1", 0))
        return [reservation.getsockname()[1] for reservation in reservations]


def wait_for(check, description):
    """Poll a service condition until it succeeds or the test deadline expires."""
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if check():
            return
        time.sleep(0.03)
    raise AssertionError(f"Timed out waiting for {description}")


def stop(process):
    """Terminate a test process and wait for it to exit."""
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(8)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
    return process.returncode


def _rest_command(port):
    options = ["--factory", "--port", str(port), "--no-access-log", "--log-level", "warning"]
    return [sys.executable, "-m", "uvicorn", "services.rest:create_app", *options]


@contextmanager
def _test_process(command, env):
    with subprocess.Popen(command, env=env) as process:
        try:
            yield process
        finally:
            stop(process)


class ServicesTest(unittest.TestCase):
    """Run configured partitions, PostgreSQL, and REST together."""

    def test_replay_after_one_downstream_commit(self):
        """Replay a failed market-data transaction after backoffice has committed."""
        dsn = os.environ["SIMX_HISTORY_DSN"]
        day = trading_date(2026, 12, 12)
        with tempfile.TemporaryDirectory(prefix="simx-partial-commit-") as temporary:
            journal = Path(temporary) / "session.journal"
            records = (
                (1, 100),
                (2, 0, 102),  # Legacy contract record without scale metadata.
                (2, 1, 200, 25, 2),  # Previous multiplier-only contract record.
                (2, 3, 200, 1, 2, 5),
                (7, 10),
                (7, 20),
                (4, 1, 101, 0, 105, 2, 10, 20, 1, 2, 2),
            )
            journal.write_bytes(
                HEADER.pack(FORMAT)
                + b"".join(RECORD.pack(*row, *([0] * (20 - len(row)))) for row in records)
            )
            schema = history_schema(journal.parent)
            init_tables(dsn, schema)
            with connect(dsn, REFDATA, schema) as reference:
                reference.execute("ALTER TABLE contracts DROP COLUMN tick_size_units")
                reference.execute(
                    "ALTER TABLE contracts RENAME COLUMN price_multiplier TO tick_size"
                )
                reference.execute(
                    "INSERT INTO contracts VALUES (%s, 0, 2, 'GAMMA', 80, '0.125')", (day,)
                )
            init_tables(dsn, schema)
            with ExitStack() as cleanup:
                connections = [cleanup.enter_context(connect(dsn, db, schema)) for db in SCHEMAS]
                reference, backoffice, marketdata = connections
                writers = cleanup.enter_context(ThreadPoolExecutor(max_workers=2))
                ingester = Ingester(
                    connections, NativeSnapshots(bin_path()), schema, writers=writers
                )
                self.assertEqual(
                    reference.execute(
                        "SELECT tick_size_units, price_multiplier FROM contracts"
                    ).fetchone(),
                    {"tick_size_units": 1, "price_multiplier": "0.125"},
                )
                marketdata.execute("ALTER TABLE trades ADD CONSTRAINT reject_trade CHECK (false)")
                with self.assertRaises(CheckViolation):
                    ingester.ingest(journal, day, 0, len(records))
                self.assertIsNone(reference.execute("SELECT * FROM journal_checkpoints").fetchone())
                with connect(dsn, BACKOFFICE, schema) as reader:
                    self.assertEqual(
                        reader.execute("SELECT count(*) AS n FROM executions").fetchone()["n"], 2
                    )
                self.assertIsNone(marketdata.execute("SELECT * FROM trades").fetchone())

                marketdata.execute("ALTER TABLE trades DROP CONSTRAINT reject_trade")
                self.assertEqual(ingester.ingest(journal, day, 0, len(records)), len(records))
                self.assertEqual(ingester.ingest(journal, day, 0, len(records)), 0)
                self.assertEqual(
                    reference.execute(
                        "SELECT symbol, tick_size_units, price_multiplier "
                        "FROM contracts ORDER BY instrument_id"
                    ).fetchall(),
                    [
                        {"symbol": "ALPHA", "tick_size_units": 1, "price_multiplier": "1"},
                        {"symbol": "BETA", "tick_size_units": 1, "price_multiplier": "0.25"},
                        {"symbol": "GAMMA", "tick_size_units": 1, "price_multiplier": "0.125"},
                        {"symbol": "DELTA", "tick_size_units": 5, "price_multiplier": "0.01"},
                    ],
                )
                self.assertEqual(
                    reference.execute("SELECT record_count FROM journal_checkpoints").fetchone(),
                    {"record_count": len(records)},
                )
                self.assertEqual(
                    backoffice.execute(
                        "SELECT bought_quantity, sold_quantity FROM positions "
                        "ORDER BY participant_id"
                    ).fetchall(),
                    [
                        {"bought_quantity": 2, "sold_quantity": 0},
                        {"bought_quantity": 0, "sold_quantity": 2},
                    ],
                )
                self.assertEqual(
                    marketdata.execute(
                        "SELECT traded_quantity, ttv FROM contract_totals"
                    ).fetchone(),
                    {"traded_quantity": 2, "ttv": 210},
                )

    def test_invalid_tick_size_config(self):
        """Reject invalid decimal tick sizes and unassigned symbols."""
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "config.json"
            binaries = bin_path()
            native = NativeSnapshots(binaries)
            config = {
                "trading_date": "20261212",
                "runtime_dir": "runtime",
                "credentials_file": "credentials",
                "partitions": [
                    {"partition_id": 0, "order_port": 9000, "feed_port": 9001, "symbols": ["ALPHA"]}
                ],
            }
            for value in (0.05, 0, -5, True, "0", "-0.1", "1e-3", "0.0000000000000000001"):
                with self.subTest(value=value):
                    path.write_text(json.dumps(dict(config, tick_sizes={"ALPHA": value})))
                    with self.assertRaisesRegex(ValueError, "Invalid tick size"):
                        load_config(path, native, binaries)
            path.write_text(
                json.dumps(
                    dict(config, tick_sizes={"ALPHA": "0.055"}, price_multipliers={"ALPHA": "0.01"})
                )
            )
            with self.assertRaisesRegex(ValueError, "whole multiple"):
                load_config(path, native, binaries)
            path.write_text(json.dumps(dict(config, tick_sizes={"BETA": "0.25"})))
            with self.assertRaisesRegex(ValueError, "unassigned contracts"):
                load_config(path, native, binaries)

    # Keep session setup, assertions, and shutdown in one ordered fixture.
    def test_partitions_and_accounts(self):  # pylint: disable=too-many-locals,too-many-statements
        """Verify fills, account isolation and replay across runtime directories."""
        order_a, feed_a, order_b, feed_b, rest = reserve_ports(5)
        alice, bob = b"a" * 32, b"b" * 32
        date = "20261212"
        with tempfile.TemporaryDirectory(prefix="simx-service-test-", dir="/tmp") as temp:
            directory = Path(temp)
            credentials = directory / "credentials"
            credentials.write_text(f"20 {bob.hex()}\n10 {alice.hex()}\n")
            credentials.chmod(0o600)
            ltp = directory / "runtime/3/ltp"
            ltp.mkdir(parents=True)
            (ltp / "ltp_seed.csv").write_text("symbol,price\nALPHA,85\n")
            config = directory / "partitions.json"
            config.write_text(
                json.dumps(
                    {
                        "trading_date": date,
                        "runtime_dir": "runtime",
                        "credentials_file": "credentials",
                        "tick_sizes": {"ALPHA": "0.0500"},
                        "price_multipliers": {"ALPHA": "0.01"},
                        "partitions": [
                            {
                                "partition_id": 3,
                                "order_port": order_a,
                                "feed_port": feed_a,
                                "symbols": ["ALPHA"],
                            },
                            {
                                "partition_id": 8,
                                "order_port": order_b,
                                "feed_port": feed_b,
                                "symbols": ["GAMMA"],
                            },
                        ],
                    }
                )
            )
            env = {**os.environ, "SIMX_CONFIG": str(config)}

            def get(path, token=None, port=rest):
                headers = {"Authorization": f"Bearer {token.hex()}"} if token else {}
                request = Request(f"http://127.0.0.1:{port}/v1/{path}", headers=headers)
                try:
                    with urlopen(request, timeout=2) as reply:
                        return reply.status, json.load(reply)
                except HTTPError as error:
                    return error.code, json.load(error)
                except URLError:
                    return 0, {}

            subprocess.run(
                [sys.executable, "-m", "services.history", "--init", config],
                env=env,
                check=True,
            )
            with ExitStack() as cleanup:
                history = cleanup.enter_context(
                    _test_process([sys.executable, "-m", "services.history", str(config)], env=env)
                )
                cleanup.enter_context(_test_process(_rest_command(rest), env))
                wait_for(lambda: bool(get("partitions")[1]), "PostgreSQL contract routing")
                alpha = get("contracts/ALPHA")[1]
                self.assertEqual(alpha["session_state"], "unavailable")
                self.assertEqual(alpha["tick_size"], 5)
                self.assertNotIn("tick_size_units", alpha)
                self.assertEqual(alpha["price_multiplier"], "0.01")
                self.assertEqual(
                    alpha["partition"],
                    {
                        "partition_id": 3,
                        "order_port": order_a,
                        "feed_port": feed_a,
                    },
                )
                self.assertEqual(get("accounts/me")[0], 401)
                self.assertEqual(get("accounts/me", b"x" * 32)[0], 401)
                self.assertEqual(get("accounts/me", alice)[0], 503)

                launcher = cleanup.enter_context(
                    _test_process(
                        [sys.executable, "-m", "services.run_partitions", str(config)], env=env
                    )
                )
                wait_for(lambda: get("accounts/me", alice)[0] == 200, "both workers")
                self.assertEqual(get("contracts/alpha")[1]["ltp"], 85)
                self.assertEqual(get("contracts/GAMMA")[1]["ltp"], 0)
                self.assertEqual(get("contracts/BETA")[0], 404)
                self.assertEqual(get("accounts/me", alice)[1]["positions"], [])

                # The expected order and feed fields stay named in the fixture.
                def fill(  # pylint: disable=too-many-arguments,too-many-positional-arguments
                    order_port,
                    feed_port,
                    instrument,
                    wrong_instrument,
                    price,
                    quantity,
                    *,
                    self_trade=False,
                ):
                    with socket.create_connection(("127.0.0.1", feed_port), timeout=3) as feed:
                        self.assertEqual(receive(feed), (3, (0,)))
                        kind, quote = receive(feed)
                        self.assertEqual((kind, quote[2]), (4, instrument))
                        self.assertEqual(receive(feed), (5, (0,)))
                        with (
                            login(order_port, 10, alice) as buyer,
                            login(order_port, 20, bob) as seller,
                        ):
                            buyer.sendall(
                                frame(
                                    10,
                                    1,
                                    1,
                                    instrument=wrong_instrument,
                                    side=1,
                                    kind=1,
                                    price=price,
                                    quantity=1,
                                )
                            )
                            self.assertEqual(tcp_result(buyer, 10)[5], 5)
                            maker, maker_id = (buyer, 10) if self_trade else (seller, 20)
                            maker.sendall(
                                frame(
                                    maker_id,
                                    2,
                                    1,
                                    instrument=instrument,
                                    side=2,
                                    kind=1,
                                    price=price,
                                    quantity=quantity,
                                )
                            )
                            self.assertEqual(tcp_result(maker, maker_id)[5], 1)
                            buyer.sendall(
                                frame(
                                    10,
                                    3,
                                    1,
                                    instrument=instrument,
                                    side=1,
                                    kind=2,
                                    quantity=quantity,
                                )
                            )
                            self.assertEqual(tcp_result(buyer, 10)[7], quantity)
                        self.assertEqual(receive(feed)[0], 2)  # Resting quote.
                        kind, trade = receive(feed)
                        self.assertEqual(
                            (kind, trade[0], *trade[2:]), (1, 2, instrument, price, quantity)
                        )

                fill(order_a, feed_a, 0, 2, 100, 4)
                fill(order_b, feed_b, 2, 0, 120, 3, self_trade=True)
                with login(order_a, 10, alice) as buyer, login(order_a, 20, bob) as seller:
                    buyer.sendall(frame(10, 4, 1, side=1, kind=1, price=90, quantity=2))
                    resting_bid = tcp_result(buyer, 10)[4]
                    seller.sendall(frame(20, 5, 1, side=2, kind=1, price=105, quantity=2))
                    self.assertEqual(tcp_result(seller, 20)[5], 1)
                    buyer.sendall(frame(10, 6, 3, order=resting_bid, price=105, quantity=2))
                    self.assertEqual(tcp_result(buyer, 10)[7], 2)

                with login(order_a, 10, alice) as buyer:
                    buyer.sendall(frame(10, 7, 1, side=1, kind=1, price=91, quantity=1))
                    self.assertEqual(tcp_result(buyer, 10)[5:7], [5, 3])
                    buyer.sendall(frame(10, 8, 1, side=1, kind=1, price=90, quantity=1))
                    resting = tcp_result(buyer, 10)[4]
                    buyer.sendall(frame(10, 9, 3, order=resting, price=91, quantity=2))
                    self.assertEqual(tcp_result(buyer, 10)[5:9], [5, 3, 0, 1])
                    buyer.sendall(frame(10, 10, 2, order=resting))
                    self.assertEqual(tcp_result(buyer, 10)[5], 4)

                wait_for(
                    lambda: all(
                        get(f"contracts/{symbol}")[1].get("ltp") == price
                        for symbol, price in (("ALPHA", 105), ("GAMMA", 120))
                    ),
                    "history ingestion across both partitions",
                )
                contracts = {value["symbol"]: value for value in get("contracts")[1]}
                routes = {value["partition_id"]: value for value in get("partitions")[1]}
                for value in contracts.values():
                    route = routes[value["partition_id"]]
                    self.assertEqual(
                        value["partition"],
                        {key: route[key] for key in ("partition_id", "order_port", "feed_port")},
                    )
                    self.assertEqual(get(f"contracts/{value['symbol']}")[1], value)
                    self.assertNotIn("tick_size_units", value)
                self.assertEqual(
                    [
                        (
                            contracts[s]["partition_id"],
                            contracts[s]["ltp"],
                            contracts[s]["traded_quantity"],
                            contracts[s]["ttv"],
                            contracts[s]["tick_size"],
                        )
                        for s in ("ALPHA", "GAMMA")
                    ],
                    [(3, 105, 6, 610, 5), (8, 120, 3, 360, 1)],
                )
                alice_account = get("accounts/me", alice)[1]
                bob_account = get("accounts/me", bob)[1]
                self.assertEqual(alice_account["participant_id"], 10)
                self.assertEqual(
                    [
                        (p["symbol"], p["bought_quantity"], p["sold_quantity"], p["net_quantity"])
                        for p in alice_account["positions"]
                    ],
                    [("ALPHA", 6, 0, 6), ("GAMMA", 3, 3, 0)],
                )
                self.assertEqual(
                    [(p["symbol"], p["net_quantity"]) for p in bob_account["positions"]],
                    [("ALPHA", -6)],
                )

                history_date = "trading_date=2026-12-12"
                trade_query = f"history/trades?symbol=ALPHA&{history_date}"
                trades = get(trade_query)[1]
                self.assertEqual(
                    [(row["price_ticks"], row["quantity"]) for row in trades], [(100, 4), (105, 2)]
                )
                self.assertTrue(all("participant_id" not in row for row in trades))
                self.assertGreater(len(get(f"history/quotes?symbol=ALPHA&{history_date}")[1]), 0)
                alpha_history = get(f"history/contracts/ALPHA?{history_date}")[1]
                self.assertEqual(alpha_history["ttv"], 610)
                self.assertEqual(alpha_history["tick_size"], 5)
                self.assertNotIn("tick_size_units", alpha_history)
                self.assertEqual(alpha_history["price_multiplier"], "0.01")
                archived = get(f"history/contracts?{history_date}")[1]
                self.assertTrue(all("tick_size_units" not in row for row in archived))
                self.assertEqual(
                    {row["symbol"]: row["tick_size"] for row in archived},
                    {"ALPHA": 5, "GAMMA": 1},
                )
                order_query = f"history/accounts/me/orders?{history_date}"
                self.assertEqual(get(order_query)[0], 401)
                bob_orders = get(order_query, bob)[1]
                self.assertEqual(len(bob_orders), 2)
                self.assertTrue(all(row["participant_id"] == 20 for row in bob_orders))
                self.assertEqual(
                    len(get(f"history/accounts/me/executions?{history_date}", alice)[1]), 4
                )

                self.assertEqual(stop(launcher), 0)
                native = NativeSnapshots(Path(env.get("SIMX_BIN_DIR", "bin")))
                for partition, symbol, participant, quantities in (
                    (3, "ALPHA", 10, [6, 0]),
                    (3, "ALPHA", 20, [0, 6]),
                    (8, "GAMMA", 10, [3, 3]),
                ):
                    path = directory / "runtime" / str(partition) / f"{date}.snapshot"
                    state, rows = native.read(path, date, participant)
                    self.assertEqual(state, "closed")
                    self.assertEqual(rows[native.instrument_id(symbol)][4:6], quantities)
                wait_for(
                    lambda: all(
                        get(f"contracts/{symbol}")[1].get("session_state") == "closed"
                        for symbol in ("ALPHA", "GAMMA")
                    ),
                    "persisted session close",
                )
                self.assertEqual(stop(history), 0)
                # Simulate a crash after downstream commits but before a checkpoint.
                # The test runner provisions a throwaway cluster for this replay.
                with connect(
                    env["SIMX_HISTORY_DSN"], REFDATA, history_schema(directory / "runtime")
                ) as connection:
                    connection.execute(
                        "UPDATE journal_checkpoints SET record_count=0 WHERE trading_date=%s",
                        ("2026-12-12",),
                    )
                subprocess.run(
                    [sys.executable, "-m", "services.history", str(config), "--once"],
                    env=env,
                    check=True,
                )
                self.assertEqual(get(trade_query)[1], trades)
                self.assertEqual(get(f"history/contracts/ALPHA?{history_date}")[1], alpha_history)
                self.assertEqual(get("contracts/ALPHA")[1]["ttv"], 610)
                self.assertEqual(get("accounts/me", bob)[1]["positions"][0]["net_quantity"], -6)
                for symbol, partition in (("ALPHA", 3), ("GAMMA", 8)):
                    self.assertEqual(get(f"contracts/{symbol}")[1]["session_state"], "closed")
                    self.assertTrue(
                        (directory / f"runtime/{partition}/ltp/ltp_latest.csv").is_symlink()
                    )

                # A fresh runtime on the same database reuses the original date and partition.
                fresh_ltp = directory / "fresh/3/ltp"
                fresh_ltp.mkdir(parents=True)
                (fresh_ltp / "ltp_seed.csv").write_text("symbol,price\nALPHA,200\n")
                fresh_config = directory / "fresh.json"
                settings = json.loads(config.read_text())
                settings["runtime_dir"] = "fresh"
                settings["tick_sizes"] = {"ALPHA": "0.125"}
                settings["price_multipliers"] = {"ALPHA": "0.125"}
                settings["partitions"] = settings["partitions"][:1]
                fresh_config.write_text(json.dumps(settings))
                fresh_env = {**env, "SIMX_CONFIG": str(fresh_config)}
                history_command = [sys.executable, "-m", "services.history"]
                subprocess.run(
                    [*history_command, "--init", fresh_config], env=fresh_env, check=True
                )
                fresh_worker = cleanup.enter_context(
                    _test_process(
                        [sys.executable, "-m", "services.run_partitions", fresh_config],
                        env=fresh_env,
                    )
                )
                # The earlier API still serves the original runtime while a second API reads fresh.
                (fresh_rest,) = reserve_ports(1)
                cleanup.enter_context(_test_process(_rest_command(fresh_rest), fresh_env))
                fresh_history = cleanup.enter_context(
                    _test_process([*history_command, fresh_config], env=fresh_env)
                )
                wait_for(
                    lambda: get("contracts/ALPHA", port=fresh_rest)[1].get("ltp") == 200,
                    "isolated opening price for a reused date and partition",
                )
                fill(order_a, feed_a, 0, 2, 201, 2)
                self.assertEqual(stop(fresh_worker), 0)
                wait_for(
                    lambda: (
                        get("contracts/ALPHA", port=fresh_rest)[1].get("session_state") == "closed"
                    ),
                    "isolated clean close",
                )
                self.assertEqual(stop(fresh_history), 0)
                subprocess.run(
                    [*history_command, "--once", fresh_config], env=fresh_env, check=True
                )
                fresh_trades = get(trade_query, port=fresh_rest)[1]
                self.assertEqual(
                    [(row["price_ticks"], row["quantity"]) for row in fresh_trades], [(201, 2)]
                )
                self.assertEqual(get("contracts/ALPHA", port=fresh_rest)[1]["ttv"], 402)
                self.assertEqual(
                    get(f"history/contracts/ALPHA?{history_date}", port=fresh_rest)[1]["tick_size"],
                    1,
                )
                self.assertEqual(get(f"history/contracts/ALPHA?{history_date}")[1]["tick_size"], 5)
                self.assertEqual(
                    get("accounts/me", alice, port=fresh_rest)[1]["positions"][0]["net_quantity"],
                    2,
                )
                self.assertEqual(get(trade_query)[1], trades)
                self.assertEqual(get("contracts/ALPHA")[1]["ttv"], 610)


if __name__ == "__main__":
    unittest.main()
