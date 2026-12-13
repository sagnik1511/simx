# Quickstart

Run this from a SIMX development checkout with a C++17 compiler, `make`, and
Python 3. Build the three services and create an isolated session directory.

```sh
make matching-gateway order-transport market-data-distributor
control_dir=$(mktemp -d /tmp/simx.XXXXXX)
(umask 077; python3 -c 'import secrets; print(7, secrets.token_hex(32))' > "$control_dir/credentials")
printf '%s\n' "$control_dir"
```

Set `control_dir` to the printed directory in each terminal before running
its command.

## Start the partition

Start the matching worker first.

```sh
./bin/matching-gateway run "$control_dir/orders" "$control_dir/responses" 20261212 "$control_dir/ltp" "$control_dir/market"
```

Start the public distributor in a second terminal. Its TCP port is 9001.

```sh
./bin/market-data-distributor "$control_dir/market" 9001
```

Start the private order gateway in a third terminal. Its TCP port is 9000.

```sh
./bin/order-transport gateway "$control_dir/orders" 9000 "$control_dir/credentials" "$control_dir/responses"
```

## Submit a limit order and read the reply

In a fourth terminal, use the same control directory. The script logs in,
submits a buy on instrument 0 (ALPHA), and reads its result.

```sh
python3 - "$control_dir/credentials" <<'PY'
from pathlib import Path
import socket
import struct
import sys

participant, token = Path(sys.argv[1]).read_text().split()
participant = int(participant)
login = struct.pack("!B3xI8x32s", 1, participant, bytes.fromhex(token))
order = struct.pack("!BBBBIH6xQQQQ", 1, 1, 1, 1, participant, 0, 1, 0, 100, 10)
with socket.create_connection(("127.0.0.1", 9000), timeout=5) as client:
    with client.makefile("rb") as replies:
        client.sendall(login)
        if replies.read(1) != b"\x01":
            raise SystemExit("Login failed")
        client.sendall(order)
        reply = replies.read(54)
        if len(reply) != 54 or reply[0] != 3:
            raise SystemExit("Incomplete or unexpected order result")
        _, action, status, reason, instrument, request, order_id, seq, filled, working, ts = (
            struct.unpack("!BBBBH6Q", reply)
        )
        print(f"request={request} order={order_id} status={status} filled={filled} working={working}")
PY
```

For this empty book, expect an accepted result with zero filled and 10
working. A public subscriber receives an initial quote snapshot and live
updates. Use the [public feed reader](market-data.md#subscribe-from-python)
on port 9001 to see that stream.

For a complete order lifecycle and routing reference, see the
[REST and TCP client API](api-rest-tcp.md). Processes with direct control
socket access can use the [co-located SHM API](api-colo.md).

## Verify and stop

```sh
make run-test run-gateway-test run-shm-test
make run-matching-gateway-test run-market-data-test
```

Finish reading private replies before stopping the order gateway. On clean
close the matching worker writes the dated LTP snapshot and updates
`ltp_latest.csv` under the temporary session directory.
