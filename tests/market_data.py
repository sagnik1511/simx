"""Exercise the public TCP feed independently of private order replies."""

import os
from pathlib import Path
import signal
import socket
import struct
import subprocess
import sys
import tempfile

from matching_gateway import expect, frame, kill_children, login, read_line, tcp_result


FORMATS = {
    1: "!QQHQQ",  # trade
    2: "!QQH4Q",  # quote
    3: "!Q",  # snapshot begin
    4: "!QQH4Q",  # snapshot quote
    5: "!Q",  # snapshot end
    6: "!QQ",  # gap
}


def receive_exact(connection, size):
    """Read a complete frame segment from a public socket."""
    data = bytearray()
    while len(data) < size:
        chunk = connection.recv(size - len(data))
        expect(bool(chunk), "Public TCP stream closed mid-frame")
        data.extend(chunk)
    return data


def receive(connection):
    """Decode the next public message according to its type byte."""
    kind = receive_exact(connection, 1)[0]
    fmt = FORMATS[kind]
    return kind, struct.unpack(fmt, receive_exact(connection, struct.calcsize(fmt)))


def snapshot(connection, sequence, expected_ask):
    """Verify every quote in a complete public snapshot."""
    expect(receive(connection) == (3, (sequence,)), "Snapshot begins at the expected sequence")
    for instrument in range(24):
        kind, fields = receive(connection)
        quote = (0, 0, *expected_ask) if instrument == 0 else (0, 0, 0, 0)
        expect(
            kind == 4 and fields[0] == sequence and fields[2:] == (instrument, *quote),
            f"Snapshot quote for instrument {instrument} matches the book: {fields}",
        )
    expect(receive(connection) == (5, (sequence,)), "Snapshot is complete")


def event(connection, kind, sequence, *payload):
    """Verify a single sequenced public event and its payload."""
    received_kind, values = receive(connection)
    expect(
        received_kind == kind and values[0] == sequence and values[1] > 0 and values[2:] == payload,
        f"Unexpected public frame: {(received_kind, values)}",
    )


# This sequence verifies one public ring across its gap and recovery.
def run(bin_dir, directory):  # pylint: disable=too-many-locals,too-many-statements
    """Exercise fan-out, public gaps, and recovery against real services."""
    orders = directory / "orders"
    replies = directory / "replies"
    market = directory / "market"
    ltp = directory / "ltp"
    credentials = directory / "credentials"
    alice_token, bob_token = b"a" * 32, b"b" * 32
    credentials.write_text(f"10 {alice_token.hex()}\n20 {bob_token.hex()}\n")
    os.chmod(credentials, 0o600)
    with socket.socket() as reservation:
        reservation.bind(("127.0.0.1", 0))
        order_port = reservation.getsockname()[1]

    # The scenario closes these services in protocol order before final cleanup.
    children = []

    def start(executable, *args):
        proc = subprocess.Popen(  # pylint: disable=consider-using-with
            [bin_dir / executable, *map(str, args)], stdout=subprocess.PIPE, bufsize=0
        )
        children.append(proc)
        return proc

    try:
        matching = start("matching-gateway", "run", orders, replies, "20261212", ltp, market)
        expect(b"ready" in read_line(matching), "Matching worker starts")
        distributor = start("market-data-distributor", market, 0)
        public_port = int(read_line(distributor).rsplit(b":", 1)[1])
        gateway = start("order-transport", "gateway", orders, order_port, credentials, replies)
        expect(b"Listening" in read_line(gateway), "Private gateway starts")

        def subscribe():
            return socket.create_connection(("127.0.0.1", public_port), timeout=5)

        with login(order_port, 10, alice_token) as alice, login(order_port, 20, bob_token) as bob:
            with subscribe() as first:
                snapshot(first, 0, (0, 0))
                alice.sendall(frame(10, 1, 1, side=2, kind=1, price=100, quantity=8))
                expect(tcp_result(alice, 10)[4:9] == [1, 1, 0, 0, 8], "Private order accepted")
                event(first, 2, 1, 0, 0, 0, 100, 8)

                bob.sendall(frame(20, 1, 1, side=1, kind=2, quantity=3))
                expect(tcp_result(bob, 20)[4:9] == [2, 3, 0, 3, 0], "Private order filled")
                event(first, 1, 2, 0, 100, 3)
                event(first, 2, 3, 0, 0, 0, 100, 5)

                with subscribe() as second:
                    snapshot(second, 3, (100, 5))
                    distributor.send_signal(signal.SIGSTOP)
                    _, stopped = os.waitpid(distributor.pid, os.WUNTRACED)
                    expect(os.WIFSTOPPED(stopped), "Public distributor paused")
                    attempted = 1041
                    for i in range(attempted):
                        request = i + 2
                        price = 101 + i % 2
                        quantity = 7 if i == attempted - 1 else 5
                        alice.sendall(
                            frame(10, request, 3, order=1, price=price, quantity=quantity)
                        )
                        result = tcp_result(alice, 10)
                        expect(
                            result[2] == request and result[4:9] == [1, 1, 0, 0, quantity],
                            "Private replies continue while the public ring fills",
                        )
                    distributor.send_signal(signal.SIGCONT)

                    # The final updates were dropped and no new events arrive to
                    # reveal the gap. The committed watermark must reveal it.
                    watermark = 3 + attempted
                    for client in (first, second):
                        for i in range(1024):
                            event(client, 2, i + 4, 0, 0, 0, 101 + i % 2, 5)
                        expect(receive(client) == (6, (1028, watermark)), "Tail loss reported")
                        snapshot(client, watermark, (101, 7))

                    bob.sendall(frame(20, 2, 1, side=1, kind=2, quantity=2))
                    expect(
                        tcp_result(bob, 20)[4:9] == [3, 3, 0, 2, 0], "Private fill after recovery"
                    )
                    for client in (first, second):
                        event(client, 1, watermark + 1, 0, 101, 2)
                        event(client, 2, watermark + 2, 0, 0, 0, 101, 5)
                    with subscribe() as late:
                        snapshot(late, watermark + 2, (101, 5))

        gateway.terminate()
        gateway.wait(timeout=5)
        expect(matching.wait(timeout=5) == 0, "Matching closes")
        expect(distributor.wait(timeout=5) == 0, "Public distributor closes")
        expect(
            "ALPHA,101\n" in (ltp / "ltp_latest.csv").read_text(), "Closing LTP includes last fill"
        )
    finally:
        kill_children(children)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir="/tmp") as temporary:
        run(Path(sys.argv[1]).resolve(), Path(temporary))
    print(
        "Two public TCP subscribers, tail-gap recovery, live resumption and private replies passed"
    )
