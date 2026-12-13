"""Compare the TCP path for market orders sweeping distinct price levels."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import json
import os
from pathlib import Path
import socket
import struct
import tempfile
from time import perf_counter_ns

from benchmark_support import ROOT, available_ports, managed_process, percentile, ready, token
from benchmark_support import write_credentials

COMMAND = struct.Struct("!BBBBIH6x4Q")
RESULT = struct.Struct("!BBBBH6Q")
FILL = struct.Struct("!BBH6Q")


def read_exact(connection, size):
    """Read one fixed-length field across TCP packet boundaries."""
    payload = bytearray()
    while len(payload) < size:
        data = connection.recv(size - len(payload))
        if not data:
            raise RuntimeError("Private TCP session closed during the sweep")
        payload.extend(data)
    return payload


def connect(port, participant):
    """Authenticate a loopback order session."""
    connection = socket.create_connection(("127.0.0.1", port), timeout=10)
    try:
        connection.sendall(
            struct.pack("!B3xI8x32s", 1, participant, bytes.fromhex(token(participant)))
        )
        if read_exact(connection, 1) != b"\x01":
            raise RuntimeError("Order session login failed")
        return connection
    except BaseException:
        connection.close()
        raise


def result(payload, request, quantity):
    """Read and validate the next market or limit order result."""
    kind, action, status, reason, symbol, request_id, order, seq, filled, _, _ = RESULT.unpack(
        payload
    )
    assert (kind, action, status, reason, symbol, request_id, filled) == (
        3,
        1,
        3 if quantity else 1,
        0,
        0,
        request,
        quantity,
    ), (request, kind, status, filled)
    return order, seq


def verify_fills(payload, side, orders, trade_start, ingress):
    """Verify per-price execution ordering and the originating order IDs."""
    for index, order in enumerate(orders):
        *fields, event_ns = FILL.unpack_from(payload, index * FILL.size)
        expected = [4, side, 0, trade_start + index, order, 100 + index, 1, ingress]
        assert fields == expected and event_ns > 0


def read_maker_fills(maker, orders, first_trade, ingress):
    """Drain the maker connection while the sweep is executing."""
    payload = read_exact(maker, len(orders) * FILL.size)
    verify_fills(payload, 2, orders, first_trade, ingress)


def seed_book(maker, levels):
    """Rest one lot at each level, submitting in fixed-size batches."""
    maker_ids = []
    for offset in range(0, levels, 32):
        prices = range(offset, min(offset + 32, levels))
        maker.sendall(
            b"".join(COMMAND.pack(1, 1, 2, 1, 1, 0, i + 1, 0, 100 + i, 1) for i in prices)
        )
        maker_ids.extend(result(read_exact(maker, RESULT.size), i + 1, 0)[0] for i in prices)
    return maker_ids


def measure(maker, taker, levels, sweeps, with_fills):  # pylint: disable=too-many-locals
    """Time market sends through results, excluding book setup."""
    samples = []
    first_order = 1
    next_ingress = 1
    with ThreadPoolExecutor(max_workers=1) as readers:
        for request in range(1, sweeps + 1):
            maker_ids = seed_book(maker, levels)
            taker_id = first_order + levels
            ingress = next_ingress + levels
            first_trade = (request - 1) * levels + 1
            if with_fills:
                maker_fills = readers.submit(
                    read_maker_fills, maker, maker_ids, first_trade, ingress
                )
            order = COMMAND.pack(1, 1, 1, 2, 2, 0, request, 0, 0, levels)
            fill_bytes = levels * FILL.size if with_fills else 0
            started = perf_counter_ns()
            taker.sendall(order)
            private_stream = read_exact(taker, fill_bytes + RESULT.size)
            samples.append(perf_counter_ns() - started)
            actual = result(memoryview(private_stream)[fill_bytes:], request, levels)
            assert actual == (taker_id, ingress)
            if with_fills:
                verify_fills(private_stream, 1, [taker_id] * levels, first_trade, ingress)
                maker_fills.result(timeout=10)
            first_order += levels + 1
            next_ingress += levels + 1
    return samples


def run(bin_dir, levels, sweeps, with_fills):
    """Launch a dedicated partition and both TCP sessions in a disposable directory."""
    with (
        tempfile.TemporaryDirectory(prefix="simx-sweep-", dir="/tmp") as directory,
        ExitStack() as stack,
    ):
        work = Path(directory)
        orders, replies, credentials = (
            work / name for name in ("orders", "replies", "credentials")
        )
        port = available_ports(1)[0]
        write_credentials(credentials, (1, 2))
        worker = managed_process(
            stack,
            [bin_dir / "matching-gateway", "run", orders, replies, "20261212", work / "ltp"],
            cwd=ROOT,
            env=os.environ,
        )
        ready(worker, b"Matching gateway ready")
        gateway = managed_process(
            stack,
            [bin_dir / "order-transport", "gateway", orders, str(port), credentials, replies],
            cwd=ROOT,
            env=os.environ,
        )
        ready(gateway, b"Listening")
        maker = stack.enter_context(connect(port, 1))
        taker = stack.enter_context(connect(port, 2))
        return measure(maker, taker, levels, sweeps, with_fills)


def main():
    """Print one JSON record per sweep depth."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bin_dir", type=lambda path: Path(path).resolve())
    parser.add_argument("--with-fills", action="store_true")
    parser.add_argument("--small-runs", type=int, default=128)
    parser.add_argument("--deep-runs", type=int, default=8)
    args = parser.parse_args()
    if not __debug__ or min(args.small_runs, args.deep_runs) < 1:
        parser.error("Run with assertions enabled and positive sweep counts")
    for levels, sweeps in ((16, args.small_runs), (4096, args.deep_runs)):
        timings = run(args.bin_dir, levels, sweeps, args.with_fills)
        print(
            json.dumps(
                {
                    "levels": levels,
                    "samples": sweeps,
                    "fills_per_trade": 2 if args.with_fills else 0,
                    "p50_us": percentile(timings, 50) / 1000,
                    "p99_us": percentile(timings, 99) / 1000,
                    "max_us": max(timings) / 1000,
                }
            ),
            flush=True,
        )


if __name__ == "__main__":
    main()
