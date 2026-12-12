"""Validate partition discovery, native fills and private account REST end to end."""

from contextlib import ExitStack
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

import psycopg

from market_data import receive
from matching_gateway import frame, login, tcp_result


def reserve_ports(count):
    with ExitStack() as sockets:
        ports = []
        for _ in range(count):
            reservation = sockets.enter_context(socket.socket())
            reservation.bind(("127.0.0.1", 0))
            ports.append(reservation.getsockname()[1])
        return ports


def wait_for(check, description):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if check():
            return
        time.sleep(0.03)
    raise AssertionError(f"Timed out waiting for {description}")


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(8)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
    return process.returncode


class ServicesTest(unittest.TestCase):
    def test_partitions_and_accounts(self):
        order_a, feed_a, order_b, feed_b, rest = reserve_ports(5)
        alice, bob = b"a" * 32, b"b" * 32
        date = "20261212"
        with tempfile.TemporaryDirectory(prefix="simx-service-test-", dir="/tmp") as temp:
            directory = Path(temp)
            credentials = directory / "credentials"
            credentials.write_text(f"10 {alice.hex()}\n20 {bob.hex()}\n")
            credentials.chmod(0o600)
            ltp = directory / "runtime/3/ltp"
            ltp.mkdir(parents=True)
            (ltp / "ltp_seed.csv").write_text("symbol,price\nALPHA,85\n")
            config = directory / "partitions.json"
            config.write_text(json.dumps({
                "trading_date": date, "runtime_dir": "runtime", "credentials_file": "credentials",
                "partitions": [
                    {"partition_id": 3, "order_port": order_a, "feed_port": feed_a, "symbols": ["ALPHA"]},
                    {"partition_id": 8, "order_port": order_b, "feed_port": feed_b, "symbols": ["GAMMA"]},
                ],
            }))
            env = {**os.environ, "SIMX_CONFIG": str(config)}

            def get(path, token=None):
                headers = {"Authorization": f"Bearer {token.hex()}"} if token else {}
                request = Request(f"http://127.0.0.1:{rest}/v1/{path}", headers=headers)
                try:
                    with urlopen(request, timeout=2) as reply:
                        return reply.status, json.load(reply)
                except HTTPError as error:
                    return error.code, json.load(error)
                except URLError:
                    return 0, {}

            with ExitStack() as cleanup:
                history = subprocess.Popen([sys.executable, "-m", "services.history", str(config)], env=env)
                cleanup.callback(stop, history)
                api = subprocess.Popen([
                    sys.executable, "-m", "uvicorn", "services.rest:create_app", "--factory",
                    "--port", str(rest), "--no-access-log", "--log-level", "warning",
                ], env=env)
                cleanup.callback(stop, api)
                wait_for(lambda: bool(get("partitions")[1]), "PostgreSQL contract routing")
                alpha = get("contracts/ALPHA")[1]
                self.assertEqual(alpha["session_state"], "unavailable")
                self.assertEqual(alpha["partition"], {
                    "partition_id": 3, "order_port": order_a, "feed_port": feed_a,
                })
                self.assertEqual(get("accounts/me")[0], 401)
                self.assertEqual(get("accounts/me", b"x" * 32)[0], 401)
                self.assertEqual(get("accounts/me", alice)[0], 503)

                launcher = subprocess.Popen([sys.executable, "-m", "services.run_partitions", str(config)], env=env)
                cleanup.callback(stop, launcher)
                wait_for(lambda: get("accounts/me", alice)[0] == 200, "both workers")
                self.assertEqual(get("contracts/alpha")[1]["ltp"], 85)
                self.assertEqual(get("contracts/GAMMA")[1]["ltp"], 0)
                self.assertEqual(get("contracts/BETA")[0], 404)
                self.assertEqual(get("accounts/me", alice)[1]["positions"], [])

                def fill(order_port, feed_port, instrument, wrong_instrument, price, quantity, self_trade=False):
                    with socket.create_connection(("127.0.0.1", feed_port), timeout=3) as feed:
                        self.assertEqual(receive(feed), (3, (0,)))
                        kind, quote = receive(feed)
                        self.assertEqual((kind, quote[2]), (4, instrument))
                        self.assertEqual(receive(feed), (5, (0,)))
                        with login(order_port, 10, alice) as buyer, login(order_port, 20, bob) as seller:
                            buyer.sendall(frame(10, 1, 1, instrument=wrong_instrument, side=1,
                                                kind=1, price=price, quantity=1))
                            self.assertEqual(tcp_result(buyer, 10)[5], 5)
                            maker, maker_id = (buyer, 10) if self_trade else (seller, 20)
                            maker.sendall(frame(maker_id, 2, 1, instrument=instrument, side=2,
                                                kind=1, price=price, quantity=quantity))
                            self.assertEqual(tcp_result(maker, maker_id)[5], 1)
                            buyer.sendall(frame(10, 3, 1, instrument=instrument, side=1,
                                                kind=2, quantity=quantity))
                            self.assertEqual(tcp_result(buyer, 10)[7], quantity)
                        self.assertEqual(receive(feed)[0], 2)  # Resting quote.
                        kind, trade = receive(feed)
                        self.assertEqual((kind, trade[0], *trade[2:]), (1, 2, instrument, price, quantity))

                fill(order_a, feed_a, 0, 2, 100, 4)
                fill(order_b, feed_b, 2, 0, 120, 3, self_trade=True)
                with login(order_a, 10, alice) as buyer, login(order_a, 20, bob) as seller:
                    buyer.sendall(frame(10, 4, 1, side=1, kind=1, price=90, quantity=2))
                    resting_bid = tcp_result(buyer, 10)[4]
                    seller.sendall(frame(20, 5, 1, side=2, kind=1, price=105, quantity=2))
                    self.assertEqual(tcp_result(seller, 20)[5], 1)
                    buyer.sendall(frame(10, 6, 3, order=resting_bid, price=105, quantity=2))
                    self.assertEqual(tcp_result(buyer, 10)[7], 2)

                wait_for(lambda: all(get(f"contracts/{symbol}")[1].get("ltp") == price
                                     for symbol, price in (("ALPHA", 105), ("GAMMA", 120))),
                         "history ingestion across both partitions")
                contracts = {value["symbol"]: value for value in get("contracts")[1]}
                routes = {value["partition_id"]: value for value in get("partitions")[1]}
                for value in contracts.values():
                    route = routes[value["partition_id"]]
                    self.assertEqual(value["partition"], {
                        key: route[key] for key in ("partition_id", "order_port", "feed_port")
                    })
                    self.assertEqual(get(f'contracts/{value["symbol"]}')[1], value)
                self.assertEqual([(contracts[s]["partition_id"], contracts[s]["ltp"],
                                   contracts[s]["traded_quantity"], contracts[s]["ttv"])
                                  for s in ("ALPHA", "GAMMA")], [(3, 105, 6, 610), (8, 120, 3, 360)])
                alice_account = get("accounts/me", alice)[1]
                bob_account = get("accounts/me", bob)[1]
                self.assertEqual(alice_account["participant_id"], 10)
                self.assertEqual([(p["symbol"], p["bought_quantity"], p["sold_quantity"], p["net_quantity"])
                                  for p in alice_account["positions"]], [("ALPHA", 6, 0, 6), ("GAMMA", 3, 3, 0)])
                self.assertEqual([(p["symbol"], p["net_quantity"]) for p in bob_account["positions"]],
                                 [("ALPHA", -6)])

                history_date = "trading_date=2026-12-12"
                trade_query = f"history/trades?symbol=ALPHA&{history_date}"
                trades = get(trade_query)[1]
                self.assertEqual([(row["price_ticks"], row["quantity"]) for row in trades], [(100, 4), (105, 2)])
                self.assertTrue(all("participant_id" not in row for row in trades))
                self.assertGreater(len(get(f"history/quotes?symbol=ALPHA&{history_date}")[1]), 0)
                self.assertEqual(get(f"history/contracts/ALPHA?{history_date}")[1]["ttv"], 610)
                order_query = f"history/accounts/me/orders?{history_date}"
                self.assertEqual(get(order_query)[0], 401)
                bob_orders = get(order_query, bob)[1]
                self.assertEqual(len(bob_orders), 2)
                self.assertTrue(all(row["participant_id"] == 20 for row in bob_orders))
                self.assertEqual(len(get(f"history/accounts/me/executions?{history_date}", alice)[1]), 4)

                self.assertEqual(stop(launcher), 0)
                wait_for(lambda: all(get(f"contracts/{symbol}")[1].get("session_state") == "closed"
                                     for symbol in ("ALPHA", "GAMMA")), "persisted session close")
                self.assertEqual(stop(history), 0)
                # Simulate a crash after downstream commits but before a checkpoint.
                # The test runner provisions a throwaway cluster for this replay.
                with psycopg.connect(env["SIMX_HISTORY_DSN"], dbname="simx_refdata") as connection:
                    connection.execute("UPDATE journal_checkpoints SET record_count=0 WHERE trading_date=%s",
                                       ("2026-12-12",))
                subprocess.run([sys.executable, "-m", "services.history", str(config), "--once"],
                               env=env, check=True)
                self.assertEqual(get(trade_query)[1], trades)
                self.assertEqual(get("contracts/ALPHA")[1]["ttv"], 610)
                self.assertEqual(get("accounts/me", bob)[1]["positions"][0]["net_quantity"], -6)
                for symbol, partition in (("ALPHA", 3), ("GAMMA", 8)):
                    self.assertEqual(get(f"contracts/{symbol}")[1]["session_state"], "closed")
                    self.assertTrue((directory / f"runtime/{partition}/ltp/ltp_latest.csv").is_symlink())


if __name__ == "__main__":
    unittest.main()
