"""Exercise the real TCP gateway, matching worker, and SHM response reader."""

import argparse
import os
from pathlib import Path
import select
import signal
import socket
import struct
import subprocess
import tempfile


def expect(condition, message):
    """Fail the integration scenario with a description of the unmet expectation."""
    if not condition:
        raise AssertionError(message)


def read_line(process):
    """Read a service startup or response line within the socket-test deadline."""
    ready, _, _ = select.select([process.stdout], [], [], 5)
    expect(bool(ready), f"Timed out waiting for {process.args[0]}")
    line = process.stdout.readline()
    expect(bool(line), f"Unexpected EOF from {process.args[0]}")
    return line


# The wire fields stay explicit at every call site.
def frame(  # pylint: disable=too-many-arguments
    participant, request, action, *, instrument=0, order=0, side=0, kind=0, price=0, quantity=0
):
    """Encode a client command for the fixed-length TCP order protocol."""
    return struct.pack(
        "!BBBBIH6xQQQQ",
        1,
        action,
        side,
        kind,
        participant,
        instrument,
        request,
        order,
        price,
        quantity,
    )


def login(port, participant, token):
    """Connect and wait for the gateway to acknowledge participant authentication."""
    client = socket.create_connection(("127.0.0.1", port), timeout=5)
    client.sendall(struct.pack("!B3xI8x32s", 1, participant, token))
    expect(client.recv(1) == b"\x01", f"Login failed for {participant}")
    return client


def kill_children(children):
    """Kill surviving test services and close their output pipes."""
    for process in reversed(children):
        if process.poll() is None:
            process.kill()
        process.wait(timeout=5)
        process.stdout.close()


# Assertions follow one session in wire order and share its clients.
def run(bin_dir, directory, private_tcp=False, *, workers=1):  # pylint: disable=too-many-locals,too-many-statements
    """Exercise matching, private result routing, public events, and closing prices."""
    orders = directory / "orders"
    responses = directory / "responses"
    public_path = directory / "market"
    credentials = directory / "credentials"
    ltp = directory / "ltp"
    token_a = b"a" * 32
    token_b = b"b" * 32
    credentials.write_text(f"10 {token_a.hex()}\n20 {token_b.hex()}\n")
    os.chmod(credentials, 0o600)

    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        port = listener.getsockname()[1]

    # The scenario closes these services in protocol order before final cleanup.
    children = []

    def start(program, *args):
        process = subprocess.Popen(  # pylint: disable=consider-using-with
            [bin_dir / program, *map(str, args)], stdout=subprocess.PIPE, bufsize=0
        )
        children.append(process)
        return process

    try:
        public_args = [public_path] if private_tcp else []
        worker = start("matching-gateway", "run", orders, responses, "20261212", ltp, *public_args)
        expect(b"ready" in read_line(worker), "Matching worker is ready")
        public_reader = start("matching-gateway", "public", public_path) if private_tcp else None
        consumer = None if private_tcp else start("matching-gateway", "responses", responses)
        response_args = [responses] if private_tcp else []
        gateway_program = "order-transport-sharded" if workers > 1 else "order-transport"
        if workers > 1:
            response_args.append(workers)
        gateway = start(gateway_program, "gateway", orders, port, credentials, *response_args)
        expect(b"Listening" in read_line(gateway), "TCP gateway is ready")

        sequence = 0

        # Each expected response field is explicit in the wire test.
        def result(  # pylint: disable=too-many-arguments,too-many-positional-arguments
            participant, request, action, order, status, reason, filled, working, instrument=0
        ):
            nonlocal sequence
            sequence += 1
            if private_tcp:
                row = tcp_result(alice if participant == 10 else bob, participant)
            else:
                row = list(map(int, read_line(consumer).split()))
            expected = [
                sequence,
                participant,
                request,
                action,
                order,
                status,
                reason,
                filled,
                working,
                instrument,
            ]
            expect(row[:-1] == expected and row[-1] > 0, f"Expected {expected}, got {row}")

        def fills(trade, taker_order, maker_order, price, quantity, *, instrument=0):  # pylint: disable=too-many-arguments
            expected = [
                (20, 1, instrument, trade, taker_order, price, quantity, sequence + 1),
                (10, 2, instrument, trade, maker_order, price, quantity, sequence + 1),
            ]
            for wanted, client in zip(expected, (bob, alice)):
                if private_tcp:
                    row = (wanted[0], *tcp_fill(client))
                else:
                    tag, *words = read_line(consumer).split()
                    expect(tag == b"fill", "SHM ring routes a tagged fill")
                    shm_fields = tuple(map(int, words))
                    order = (1, 3, 4, 0, 2, 5, 6, 7, 8)
                    row = tuple(shm_fields[index] for index in order)
                expect(row[:-1] == wanted and row[-1] > 0, f"Expected fill {wanted}, got {row}")

        with login(port, 10, token_a) as alice, login(port, 20, token_b) as bob:
            alice.sendall(frame(10, 1, 1, side=2, kind=1, price=100, quantity=10))
            result(10, 1, 1, 1, 1, 0, 0, 10)
            bob.sendall(frame(20, 1, 1, side=1, kind=2, quantity=4))
            fills(1, 2, 1, 100, 4)
            result(20, 1, 1, 2, 3, 0, 4, 0)

            bob.sendall(frame(20, 2, 2, order=1))
            result(20, 2, 2, 1, 5, 2, 0, 0)
            alice.sendall(frame(10, 2, 3, order=1, price=100001, quantity=7))
            result(10, 2, 3, 1, 5, 3, 0, 6)
            alice.sendall(frame(10, 3, 3, order=1, price=101, quantity=7))
            result(10, 3, 3, 1, 1, 0, 0, 7)
            bob.sendall(frame(20, 3, 1, side=1, kind=2, quantity=10))
            fills(2, 3, 1, 101, 7)
            result(20, 3, 1, 3, 2, 0, 7, 0)
            alice.sendall(frame(10, 4, 2, order=1))
            result(10, 4, 2, 1, 5, 2, 0, 0)

            bob.sendall(frame(20, 4, 1, instrument=1, side=1, kind=1, price=87, quantity=9))
            result(20, 4, 1, 4, 1, 0, 0, 9, instrument=1)
            bob.sendall(frame(20, 5, 2, order=4))
            result(20, 5, 2, 4, 5, 2, 0, 0)
            bob.sendall(frame(20, 6, 2, instrument=1, order=4))
            result(20, 6, 2, 4, 4, 0, 0, 0, instrument=1)
            alice.sendall(frame(10, 5, 1, side=1, kind=1, price=100))
            result(10, 5, 1, 0, 5, 1, 0, 0)

            alice.sendall(frame(10, 6, 1, instrument=1, side=2, kind=1, price=100, quantity=3))
            result(10, 6, 1, 5, 1, 0, 0, 3, instrument=1)
            bob.sendall(frame(20, 7, 1, instrument=1, side=1, kind=1, price=90, quantity=5))
            result(20, 7, 1, 6, 1, 0, 0, 5, instrument=1)
            bob.sendall(frame(20, 8, 3, instrument=1, order=6, price=101, quantity=5))
            fills(3, 6, 5, 100, 3, instrument=1)
            result(20, 8, 3, 6, 2, 0, 3, 2, instrument=1)
            alice.sendall(frame(10, 7, 2, instrument=1, order=5))
            result(10, 7, 2, 5, 5, 2, 0, 0, instrument=1)
            bob.sendall(frame(20, 9, 2, instrument=1, order=6))
            result(20, 9, 2, 6, 4, 0, 0, 0, instrument=1)

            if private_tcp:
                # The same credential and request ID can be active on separate sessions.
                with login(port, 10, token_a) as second_alice:
                    alice.sendall(frame(10, 888, 2, order=900))
                    second_alice.sendall(frame(10, 888, 2, order=901))
                    for client, order in ((second_alice, 901), (alice, 900)):
                        reply = tcp_result(client, 10)
                        expect(
                            reply[2:9] == [888, 2, order, 5, 2, 0, 0],
                            "Private result reaches only its originating session",
                        )
                    sequence += 2

                expected_market = [
                    (2, 0, 0, 0, 100, 10),
                    (1, 0, 100, 4, 0, 0),
                    (2, 0, 0, 0, 100, 6),
                    (2, 0, 0, 0, 101, 7),
                    (1, 0, 101, 7, 0, 0),
                    (2, 0, 0, 0, 0, 0),
                    (2, 1, 87, 9, 0, 0),
                    (2, 1, 0, 0, 0, 0),
                    (2, 1, 0, 0, 100, 3),
                    (2, 1, 90, 5, 100, 3),
                    (1, 1, 100, 3, 0, 0),
                    (2, 1, 101, 2, 0, 0),
                    (2, 1, 0, 0, 0, 0),
                ]
                for index, event in enumerate(expected_market, 1):
                    feed = tuple(map(int, read_line(public_reader).split()))
                    expect(
                        feed[:-1] == (index, *event) and feed[-1] > 0,
                        f"Unexpected public record {feed}",
                    )

            # The SHM diagnostic path also exercises multiple ring wraps.
            step = 64 if private_tcp else 4096
            for first in range(1000, 5096, step):
                request_ids = range(first, first + step)
                alice.sendall(b"".join(frame(10, request, 2, order=1) for request in request_ids))
                for request in request_ids:
                    result(10, request, 2, 1, 5, 2, 0, 0)
            if private_tcp:
                expect(
                    not select.select([public_reader.stdout], [], [], 0)[0],
                    "Private rejects produce no public records",
                )
                alice.sendall(
                    frame(10, 5100, 1, instrument=2, side=1, kind=1, price=90, quantity=2)
                )
                result(10, 5100, 1, 7, 1, 0, 0, 2, instrument=2)
                bob.sendall(frame(20, 5100, 1, instrument=2, side=1, kind=1, price=90, quantity=3))
                result(20, 5100, 1, 8, 1, 0, 0, 3, instrument=2)
                quote = list(map(int, read_line(public_reader).split()))
                expect(quote[:7] == [14, 2, 2, 90, 2, 0, 0], "First bid sets the quote")
                quote = list(map(int, read_line(public_reader).split()))
                expect(quote[:7] == [15, 2, 2, 90, 5, 0, 0], "Best quote sums resting volume")

                # Suspend the public consumer long enough to fill its 1,024-slot ring.
                public_reader.send_signal(signal.SIGSTOP)
                _, stopped = os.waitpid(public_reader.pid, os.WUNTRACED)
                expect(os.WIFSTOPPED(stopped), "Public consumer stopped")
                for request in range(6000, 7040, 16):
                    batch = range(request, request + 16)
                    alice.sendall(
                        b"".join(
                            frame(
                                10,
                                i,
                                3,
                                instrument=2,
                                order=7,
                                price=89 if i % 2 == 0 else 90,
                                quantity=2,
                            )
                            for i in batch
                        )
                    )
                    for i in batch:
                        result(10, i, 3, 7, 1, 0, 0, 2, instrument=2)
                public_reader.send_signal(signal.SIGCONT)
                for seq in range(16, 1040):
                    feed = list(map(int, read_line(public_reader).split()))
                    expect(
                        feed[0] == seq and feed[1:3] == [2, 2],
                        "Public reader gets the retained quote records in order",
                    )
                alice.sendall(frame(10, 7040, 2, instrument=2, order=7))
                result(10, 7040, 2, 7, 4, 0, 0, 0, instrument=2)
                quote = list(map(int, read_line(public_reader).split()))
                expect(
                    quote[:7] == [1056, 2, 2, 90, 3, 0, 0],
                    "Feed sequence exposes the gap while private results continue",
                )

        gateway.terminate()
        gateway.wait(timeout=5)
        expect(worker.wait(timeout=5) == 0, "Matching worker drains and closes")
        reader = public_reader if private_tcp else consumer
        expect(reader.wait(timeout=5) == 0, "Feed reader drains and closes")
        latest = ltp / "ltp_latest.csv"
        expect(latest.readlink() == Path("20261212.csv"), "Closing LTP link published")
        snapshot = latest.read_text()
        expect(
            "ALPHA,101\n" in snapshot and "BETA,100\n" in snapshot,
            "Closing LTP records the last execution per instrument",
        )
    finally:
        kill_children(children)


def private_frame(client):
    """Read one complete private frame using its leading type."""
    payload = bytearray(client.recv(1))
    expect(payload and payload[0] in (3, 4), "Unknown or incomplete private frame")
    size = 54 if payload[0] == 3 else 52
    while len(payload) < size:
        chunk = client.recv(size - len(payload))
        expect(bool(chunk), "Session closed before a complete private frame")
        payload.extend(chunk)
    return payload


def tcp_fill(client):
    """Decode the next private execution frame."""
    payload = private_frame(client)
    expect(payload[0] == 4, "Expected a private fill")
    return struct.unpack("!BH6Q", payload[1:])


def tcp_result(client, participant):
    """Read through fills to the next private order result."""
    payload = private_frame(client)
    while payload[0] == 4:
        payload = private_frame(client)
    kind, action, status, reason, instrument, request, order, seq, filled, working, timestamp = (
        struct.unpack("!BBBBH6Q", payload)
    )
    expect(kind == 3, "Order result uses its one-byte response type")
    return [
        seq,
        participant,
        request,
        action,
        order,
        status,
        reason,
        filled,
        working,
        instrument,
        timestamp,
    ]


def main():
    """Run the standard or experimental private TCP integration scenario."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bin_dir", type=Path)
    parser.add_argument("--sharded", action="store_true", help="Test the experimental gateway")
    args = parser.parse_args()
    scenarios = ((True, 2), (True, 3)) if args.sharded else ((False, 1), (True, 1))
    for use_private_tcp, workers in scenarios:
        with tempfile.TemporaryDirectory(dir="/tmp") as temporary:
            run(args.bin_dir.resolve(), Path(temporary), use_private_tcp, workers=workers)
    print("Matching, SHM results, private TCP routing and public market data passed")


if __name__ == "__main__":
    main()
