# REST discovery and TCP order entry

[Client API overview](api-reference.md) · [REST endpoints](api-rest.md) · [Co-located SHM](api-colo.md)

Use HTTP to look up the contract and query account or historical data.
Send New, Cancel, and Replace over the partition's authenticated TCP order
socket. Read each private command result from that socket. The separate
public TCP feed carries live trades and quotes.

## Connect and discover a contract

Start the [configured partition, history ingester, and REST service](partition-services.md).
The examples use `http://127.0.0.1:8000` for REST. The live FastAPI server
provides interactive HTTP documentation at `/docs` and its OpenAPI document
at `/openapi.json`.

```sh
curl --fail-with-body -sS http://127.0.0.1:8000/v1/contracts/ALPHA
```

Use `instrument_id` in order messages. Keep `partition.partition_id` with
order IDs. Connect the order client to `partition.order_port` and
the [public feed client](market-data.md#subscribe-from-python) to
`partition.feed_port`. Routing supplies ports. Use the host supplied by
your deployment. The stock native TCP listeners bind to IPv4 loopback,
so the examples connect from the exchange host.

## Current REST reads

See [reference data](api-rest.md#reference-data) for partition and contract
lookups and [account data](api-rest.md#account-data) for authenticated
positions. Each endpoint shows its access requirements, request, and
response.

## Historical reads

See [historical reads](api-rest.md#historical-reads) for trades, quotes,
sessions, and account events and executions. The REST reference describes
[authentication](api-rest.md#authentication-and-formats),
[pagination](api-rest.md#pagination), and [HTTP errors](api-rest.md#http-errors).

## Authenticate and send orders over TCP

TCP v1 uses fixed-width binary frames and big-endian integers. Connect
to the discovered order port, then send the 48-byte login frame.

| Offset | Bytes | Login field |
| ---: | ---: | --- |
| 0 | 1 | Version `1` |
| 1 | 3 | Zero |
| 4 | 4 | Participant ID |
| 8 | 8 | Zero |
| 16 | 32 | Raw token bytes decoded from the hexadecimal credential |

Wait for the one-byte reply. `0x01` permits orders. `0x02` rejects login and
the connection closes. Raw v1 order frames retain the participant ID field.
It must match the logged-in identity. The C++ `OrderClient` fills it
automatically.

| Offset | Bytes | 48-byte order field |
| ---: | ---: | --- |
| 0 | 1 | Version `1` |
| 1 | 1 | Action. New `1`, Cancel `2`, Replace `3`. |
| 2 | 1 | Side for New. Buy `1` or Sell `2`. Otherwise zero. |
| 3 | 1 | Kind for New. Limit `1` or Market `2`. Otherwise zero. |
| 4 | 4 | Participant ID bound to the connection |
| 8 | 2 | Instrument ID |
| 10 | 6 | Zero |
| 16 | 8 | Client request ID |
| 24 | 8 | Exchange order ID. Zero for New. |
| 32 | 8 | Limit price in ticks for limit New and Replace. Otherwise zero. |
| 40 | 8 | Quantity for New and Replace. Zero for Cancel. |

### Order operations

An example client has logged in as participant 7 and resolved ALPHA to
instrument 0. All four commands use version `1`. This table shows the
values that go into the binary frames. The market buy is a separate New command.

| Operation | Action | Side | Kind | Request ID | Exchange order ID | Price ticks | Quantity |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| New limit buy | 1 | 1 | 1 | 1 | 0 | 100 | 10 |
| Replace that buy, assuming it received exchange order ID 1 | 3 | 0 | 0 | 2 | 1 | 101 | 8 |
| Cancel the resting buy | 2 | 0 | 0 | 3 | 1 | 0 | 0 |
| New market buy | 1 | 1 | 2 | 4 | 0 | 0 | 2 |

Use the exchange order ID returned by matching in Replace or Cancel. Each
operation must use the authenticated participant and the target instrument.
By default, an incomplete authentication or order frame expires after five
seconds and an idle session closes after 60 seconds.

### Order result

Read the entire 54-byte private result and correlate its request ID, action,
and instrument to your pending command. TCP reads can return partial
frames or several frames together.

| Offset | Bytes | 54-byte private result field |
| ---: | ---: | --- |
| 0 | 1 | Result type `0x03` |
| 1 | 1 | Action |
| 2 | 1 | [Status](api-reference.md#private-result-semantics) |
| 3 | 1 | [Rejection reason](api-reference.md#private-result-semantics) |
| 4 | 2 | Instrument ID |
| 6 | 8 | Client request ID |
| 14 | 8 | Exchange order ID |
| 22 | 8 | Partition-local ingress sequence |
| 30 | 8 | Filled quantity |
| 38 | 8 | Working quantity |
| 46 | 8 | Response timestamp in Unix epoch nanoseconds |

For a limit order that rests in an empty book, the reply has status
`Accepted (1)` and reason `None (0)`. It returns the assigned exchange
order ID, zero filled quantity, and a working quantity equal to the
submitted quantity. A successful Cancel returns `Cancelled (4)` and
zero working quantity. A request targeting a missing live order returns
`Rejected (5)` with reason `UnknownOrder (2)`.

C++ callers can use [`OrderClient`](order-gateway.md#c-client-session).
Call `login(port, credential)` first. Then use `submit(ClientNewLimitOrder)`,
`submit(ClientNewMarketOrder)`, `cancel(ClientCancelOrder)`, or
`replace(ClientReplaceOrder)` followed by `receive()`. Use one caller per
connection. See the [gateway limits](order-gateway.md#session-authentication-and-limits)
for timeouts and login behavior.

## Run a Python order cycle

Run against an isolated, empty configured book after its session appears
as open in REST. Save the code as `/tmp/simx-rest-orders.py`. The example
reads the first participant credential from the file supplied on the command
line and verifies every reply. Use a credential that is authorized for the
test partition.

```python
import json
from pathlib import Path
import socket
import struct
import sys
from urllib.parse import quote
from urllib.request import urlopen

base_url, symbol, credentials_file = sys.argv[1:]
url = f"{base_url.rstrip('/')}/v1/contracts/{quote(symbol, safe='')}"
with urlopen(url, timeout=5) as response:
    contract = json.load(response)
if contract["session_state"] != "open":
    raise SystemExit("Wait for REST to report an open partition")

participant, token = Path(credentials_file).read_text(encoding="ascii").splitlines()[0].split()
participant = int(participant)
instrument = contract["instrument_id"]
port = contract["partition"]["order_port"]
order_frame = struct.Struct("!BBBBIH6xQQQQ")
result_frame = struct.Struct("!BBBBH6Q")


def round_trip(client, replies, action, request_id, expected_status, *,
               side=0, kind=0, order_id=0, price=0, quantity=0):
    client.sendall(order_frame.pack(
        1, action, side, kind, participant, instrument,
        request_id, order_id, price, quantity,
    ))
    frame = replies.read(result_frame.size)
    if len(frame) != result_frame.size:
        raise RuntimeError("Incomplete reply. Order outcome is unknown.")
    msg_type, reply_action, status, reason, reply_inst, reply_id, exchange_id, *_ = (
        result_frame.unpack(frame)
    )
    if (msg_type, reply_action, reply_inst, reply_id) != (3, action, instrument, request_id):
        raise RuntimeError("Uncorrelated matching reply")
    if status != expected_status or reason:
        raise RuntimeError(f"Unexpected matching result: status={status}, reason={reason}")
    return exchange_id


with socket.create_connection(("127.0.0.1", port), timeout=5) as client:
    with client.makefile("rb") as replies:
        client.sendall(struct.pack("!B3xI8x32s", 1, participant, bytes.fromhex(token)))
        if replies.read(1) != b"\x01":
            raise RuntimeError("Gateway login failed")
        exchange_id = round_trip(client, replies, 1, 1, 1, side=1, kind=1,
                                 price=100, quantity=10)
        round_trip(client, replies, 3, 2, 1, order_id=exchange_id, price=101, quantity=8)
        round_trip(client, replies, 2, 3, 4, order_id=exchange_id)
        print(f"Created, replaced, and cancelled order {exchange_id}")
```

```sh
python3 /tmp/simx-rest-orders.py http://127.0.0.1:8000 ALPHA data/credentials
```
