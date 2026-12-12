# Matching gateway

```mermaid
flowchart LR
    Clients["Logged-in TCP clients"] --> TCP["TCP order gateway"]
    TCP --> Orders["SHM orders"]
    Orders --> Worker["Matching gateway"]
    Worker --> Engine["Matching engine"]
    Engine --> Worker
    Worker --> Results["Private SHM order results"]
    Results --> TCP
    TCP --> Clients
    Worker --> Market["Public SHM market data"]
    Market --> Distributor["Public TCP distributor"]
    Distributor --> Reader["Public subscribers"]
```

The matching gateway polls the order ring and dispatches each 64-byte
`OrderCommand` to `execute`, `modify`, or `cancel`. One worker owns the
matching engine, assigns exchange order IDs for New, and retains resting
order storage. Cancel and Replace require a live order with the same
participant and instrument. A full response ring stalls command processing
until the response consumer frees a slot. The worker polls SHM directly and
checks the two Unix control sockets together on a 100 µs cadence when idle.
While the response ring is full, it checks the response peer on the same
cadence.

The response ring carries one 64-byte `OrderResult` per command. Its request
ID, participant ID, and ingress sequence let the consumer correlate it to
the original command. The result includes the exchange order ID, action,
status, rejection reason, instrument ID, filled quantity, working quantity,
and response time in Unix epoch nanoseconds.

Filled quantity counts executions caused by the command. Working quantity
counts shares still resting on the affected order. A partially filled market
order therefore reports zero working quantity, as does a successful cancel.
Cancel and Replace rejection for an unknown order, a different owner, or a
different instrument share the same result code.

The TCP gateway consumes the private ring when started with its response
socket. It matches each result to the originating connection using an
internal session ID. Two connections for the same participant can reuse a
request ID. A result for a closed connection is discarded. A slow client
whose pending reply queue reaches 32 records is disconnected. Private
results use a one-byte type and a fixed 54-byte wire layout.

## Public market data

The optional public ring carries two fixed-size 64-byte record types.

| Type | Contents |
|---|---|
| Trade | Instrument, execution price, executed quantity |
| Quote | Instrument, best bid price and total bid quantity, best ask price and total ask quantity |

Each record also carries a feed sequence and event timestamp. The worker
publishes one Trade per execution, then a Quote if the top of book changed.
The worker tracks quote volumes when the feed is enabled. It gets best prices
from a read-only engine query. A side with zero volume is empty. Public volumes above the 64-bit wire limit
are reported at that limit. The public struct has no participant, session,
request, or order IDs.

When the public ring fills, dropped events still advance the feed sequence.
The matching worker keeps a quote snapshot and committed sequence watermark
alongside the public ring. The [public TCP distributor](market-data.md) uses
that state to recover quotes after a gap. Matching and private replies keep
moving during public backpressure.

## Run locally

Build from the repository root and create a private directory for the Unix
control sockets and credentials.

```sh
make matching-gateway order-transport market-data-distributor
control_dir=$(mktemp -d /tmp/simx.XXXXXX)
(umask 077; python3 -c 'import secrets; print(7, secrets.token_hex(32))' > "$control_dir/credentials")
printf '%s\n' "$control_dir"
./bin/matching-gateway run "$control_dir/orders" "$control_dir/responses" 20261212 "$control_dir/ltp" "$control_dir/market"
```

In two more terminals, set `control_dir` to the printed directory and start
the public distributor and TCP order gateway, using separate TCP ports.

```sh
./bin/market-data-distributor "$control_dir/market" 9001
```

```sh
./bin/order-transport gateway "$control_dir/orders" 9000 "$control_dir/credentials" "$control_dir/responses"
```

After logging in and submitting a command, a C++ client calls
`OrderClient::receive()` on the same connection. See the
[private response layout](order-gateway.md#private-order-results).

Subscribe to the [public feed](market-data.md) on port 9001. For local
diagnostics, `matching-gateway public PUBLIC_SOCKET` can consume the public
SHM stream directly in place of the TCP distributor. Omit the public socket
argument to run without a public consumer.
For local diagnostics, `matching-gateway responses RESPONSE_SOCKET` can
consume private results directly. Use either the TCP gateway or the
diagnostic reader as the private ring consumer.

Stop the TCP gateway to close the matching session. The worker drains
commands already published to SHM and writes the dated closing LTP snapshot
and `ltp_latest.csv` on clean close. Loss of the private response consumer ends the session. Keep that consumer
running through a normal drain. Each session starts fresh order IDs and an empty
book, with opening prices loaded from the selected LTP directory.

Run `make run-matching-gateway-test` to verify the full path with temporary
sockets, credentials, and LTP data.
