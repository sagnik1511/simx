# Matching gateway

[![Order command and result paths](diagrams/command-flow.svg)](architecture.md#one-command-through-the-exchange)

The matching gateway polls the order ring and dispatches each 64-byte
`OrderCommand` to `execute`, `modify`, or `cancel`. One worker owns the
matching engine, assigns exchange order IDs for New, and retains resting
order storage. Cancel and Replace require a live order with the same
participant and instrument. A full response ring stalls command processing
until the response consumer frees a slot. The worker drains SHM directly.
When the single-loop gateway enables notifications, the idle worker arms
a wake-up and waits on its Unix control sockets. Polling-only producers
keep the 100 µs cadence for control-socket checks. The worker also checks
the response peer at that cadence when the response ring is full.

The response ring carries 64-byte tagged `OrderEvent` records. Each
command produces one result, and each trade produces one fill for each
side before the command's result. Each fill includes the unsigned raw
execution price. The result's request ID, participant ID, and ingress sequence let the consumer correlate it to
the original command. The result includes the exchange order ID, action,
status, rejection reason, instrument ID, filled quantity, working quantity,
and response time in Unix epoch nanoseconds.

Filled quantity counts executions caused by the command. Working quantity
counts shares still resting on the affected order. A partially filled market
order therefore reports zero working quantity, as does a successful cancel.
Cancel and Replace rejection for an unknown order, a different owner, or a
different instrument share the same result code.

The TCP gateway consumes the private ring when started with its response
socket. It routes each event by participant and internal session ID.
Resting fills use the session from New or the last successful Replace.
Two connections for the same participant can reuse a request ID. Events
for a closed connection are discarded. The gateway batches queued private
bytes per connection and disconnects slow clients when their 13.5 KiB
pending buffer cannot accept another frame. TCP carries 54-byte results
and 52-byte fills, each identified by its first byte.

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
`OrderClient::receiveEvent()` on the same connection. See the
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
