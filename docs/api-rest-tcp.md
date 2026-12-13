# REST and TCP client API

[Client API reference](api-reference.md) · [Co-located shared memory](api-colo.md)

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

| Method and path | Auth | Response |
| --- | --- | --- |
| `GET /v1/partitions` | Public | Array of partitions with `partition_id`, `symbols`, `order_port`, `feed_port`, and `trading_date`. |
| `GET /v1/contracts` | Public | Array of contract summaries, ordered by partition and instrument. |
| `GET /v1/contracts/{symbol}` | Public | One contract summary. Symbol lookup is case-insensitive. |
| `GET /v1/accounts/me` | Bearer | The authenticated participant's positions across the configured partitions. |

A contract summary includes `symbol`, `instrument_id`, `partition`, and
`trading_date` as `YYYYMMDD`. The partition object contains the partition
ID and both TCP ports. The same routing fields are also present at the
top level. It reports `session_state` as `unavailable`, `open`, or
`closed` based on ingested lifecycle records. A closed partition's
routing can still be returned.

| Contract field | Meaning |
| --- | --- |
| `ltp` | Last trade price in integer ticks. Before the first trade, this is the session's opening LTP. |
| `traded_quantity` | Total executed quantity for that contract in the session. |
| `ttv` | Total traded value. Each execution contributes price in ticks times executed quantity once. |
| `last_trade_ns` | Last execution time in Unix epoch nanoseconds. Null before the first trade. |
| `counters_at_limit` | Compatibility field. The PostgreSQL-backed response currently returns false. |

LTP, traded quantity, and traded value are null while the session is
unavailable. Once open, traded quantity and traded value begin at zero.
Account responses contain `participant_id`, `trading_date`, `partitions`
and `positions`. Each position has `partition_id`, `instrument_id`,
`symbol`, `bought_quantity`, `sold_quantity`, `net_quantity`, and
`counters_at_limit`. Positions only list instruments with recorded fills
for that participant.

For private routes send `Authorization: Bearer <token>`, using your
32-byte participant credential encoded as 64 hexadecimal characters.
The server identifies the participant from the token. Private reads
return `Cache-Control: no-store`.

```sh
# SIMX_TOKEN contains your own 64-digit hex credential.
curl --fail-with-body -sS -H "Authorization: Bearer $SIMX_TOKEN" \
  http://127.0.0.1:8000/v1/accounts/me
```

## Historical reads

All history routes take a required query parameter `trading_date` in
`YYYY-MM-DD` form. Historical rows serialize their date in that same form.

| Method and path | Auth | Additional parameters and result |
| --- | --- | --- |
| `GET /v1/history/sessions` | Public | Array of sessions with partition ID and opening and closing timestamps. |
| `GET /v1/history/contracts` | Public | Array of archived symbols, partition and instrument IDs, and opening LTP. |
| `GET /v1/history/contracts/{symbol}` | Public | One archived contract with opening LTP, last price, traded quantity, traded value, and last trade time. |
| `GET /v1/history/trades` | Public | Required `symbol`. Optional `after_seq` and `limit`. Rows include `journal_seq`, trade ID, price in ticks, quantity, and event time. |
| `GET /v1/history/quotes` | Public | Required `symbol`. Optional `after_seq` and `limit`. Rows include `journal_seq`, live feed sequence, best bid and ask prices and quantities, and event time. |
| `GET /v1/history/accounts/me/orders` | Bearer | Optional `offset` and `limit`. Rows include command and result fields, request/session IDs, and the partition's ingress sequence. |
| `GET /v1/history/accounts/me/executions` | Bearer | Optional `offset` and `limit`. Rows identify the trade, the participant's order and side, the aggressor ingress sequence, and the executed price and quantity. |
| `GET /v1/history/accounts/me/positions` | Bearer | Historical bought, sold, and net quantities grouped by partition and instrument. |

`limit` defaults to 100 and accepts 1–1,000. `after_seq` and `offset`
default to zero and accept nonnegative integers. For trades and quotes,
pass the last row's `journal_seq` as the next `after_seq`. The server
applies a strict greater-than filter for that symbol and date. The
public TCP feed sequence is a different counter. Private history pages
use row offsets in partition and journal order. For stable paging use a
closed, fully ingested session.

```sh
curl --fail-with-body -sS --get http://127.0.0.1:8000/v1/history/trades \
  --data-urlencode symbol=ALPHA --data-urlencode trading_date=2026-12-13 \
  --data-urlencode after_seq=0 --data-urlencode limit=100
```

Read epoch timestamps and large integer identifiers without rounding them
through JavaScript's `Number` type. Use the private TCP result for live
order decisions. REST reads from PostgreSQL and can lag the matching engine.

| HTTP status | Meaning |
| --- | --- |
| 200 | The read succeeded. A collection can be empty. |
| 401 | Missing or invalid bearer credential. |
| 404 | Contract lookup did not find that symbol for the requested day. |
| 422 | Missing or invalid parameter, for example a missing history date or out-of-range limit. |
| 503 | History storage is unavailable, or account state is unavailable until every configured partition has opened. |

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
