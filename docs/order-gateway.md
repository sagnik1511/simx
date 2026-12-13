# TCP order gateway

[REST and TCP client API](api-rest-tcp.md)

[Shared-memory transport](order-shm.md) · [Architecture](architecture.md)

The standalone gateway accepts multiple persistent TCP clients on IPv4
loopback and publishes commands through one SHM writer. A portable
nonblocking `poll` loop supports the current macOS and Linux project targets.
The default connection limit is 256. The standalone receiver prints the
commands it reads from SHM.

![Current gateway flow and TCP receive example](diagrams/tcp-order-gateway.svg)

## Session authentication and limits

A new connection sends a 48-byte authentication frame before any order frames.
It contains version `1` at offset 0, the four-byte big-endian participant ID at
offset 4, and a 32-byte bearer token at offset 16. The remaining bytes are zero.
The gateway checks the token against its configured participant credentials
and binds the connection to that identity. It sends a single response type
byte with no payload. The client waits for this byte before sending orders.

| Type byte | Meaning |
|---:|---|
| `0x01` | Login ACK. The session may send orders. |
| `0x02` | Login reject. The gateway closes the connection after replying. |

After token authentication, the gateway resolves the participant's slot from
the matching worker's roster and caches it for the connection. An order that
claims a different participant closes the connection. The gateway stamps the
cached slot on each SHM command. The matching worker checks the slot against
the participant ID before processing the command. A valid login for an ID
absent from the partition roster still produces an invalid-command reply when
it submits to that partition.

The gateway closes idle sessions after 60 seconds by default. Authentication
and incomplete order frames have a five-second deadline. Later bytes do not
extend an incomplete frame's deadline. On descriptor exhaustion or transient
kernel resource exhaustion, the gateway pauses accepts for 100 milliseconds
while existing connections keep their service. These limits can be adjusted
through `GatewayOptions`.

The listener is scoped to IPv4 loopback. The token travels inside this local
TCP connection. The credential file has one participant ID and one
64-digit hexadecimal token per line. Use mode `0600` with the gateway user
as owner. Give each participant a distinct token.

## Framing and priority

The gateway buffers partial frames per connection and processes at most eight
frames per connection on each pass. It rotates the starting connection across
passes with ready sockets or buffered client work. An empty poll returns to
the gateway loop, which rechecks timeouts and reads private SHM results.
The gateway timestamps each complete order frame using its local
monotonic clock and decodes it directly from the connection buffer. Valid orders
receive the next ingress sequence. FIFO by ingress sequence defines delivery
order.

If the SHM ring fills, the gateway retains one already-sequenced command and
pauses TCP reads. It publishes that command before accepting another. A
successful socket write means the sender's local TCP stack accepted the bytes.
In matching mode the TCP gateway returns the engine result asynchronously.

[![Two gateway poll passes rotate the first client. If SHM fills, the gateway holds one sequenced command and retries it before reading more orders.](diagrams/gateway-ingress.svg)](diagrams/gateway-ingress.svg)

The TCP frame is a versioned 48-byte record in big-endian byte order.
Gateway-generated sequence and time fields appear only on the SHM side.

| Offset | Width | Field |
|---|---:|---|
| 0 | 1 | Version, currently `1` |
| 1 | 1 | Action, New `1`, Cancel `2`, Replace `3` |
| 2 | 1 | Side for New, Buy `1` or Sell `2`, otherwise zero |
| 3 | 1 | Kind for New, Limit `1` or Market `2`, otherwise zero |
| 4 | 4 | Participant ID |
| 8 | 2 | Instrument ID |
| 10 | 6 | Reserved, zero |
| 16 | 8 | Client request ID |
| 24 | 8 | Exchange order ID, zero for New |
| 32 | 8 | Unsigned wire price |
| 40 | 8 | Quantity |

Clients convert display prices before sending a frame. The matching
worker checks the unsigned price against the instrument's
[wire grid](api-rest.md#authentication-and-formats).

A malformed frame closes the offending connection. Client identity, order
semantics, and execution responses belong to the exchange layer.

## C++ client session

`OrderClient::login` opens a TCP connection to the local gateway, writes the
authentication frame, and waits for the ACK. A reject, invalid reply, or
failed connection throws an exception before returning a session. Pass the
participant ID and token once. Subsequent requests use the ID from the session. Each request carries its own request ID.
Cancel and Replace also carry the target exchange order ID.

```cpp
#include "simx/include/ipc/orderGateway.hpp"

using namespace simx::ipc;

void submitExample(const ParticipantCredential &credential) {
  auto client = OrderClient::login(9000, credential);
  client.submit(ClientNewLimitOrder{1, 0, OrderSide::Buy, 100, 10});
}
```

Use `submit` for limit and market orders, `cancel` for cancellation, and
`replace` for modification. Give each connection one caller. The client
uses blocking I/O and closes the connection on a write error. Order writes
report local TCP submission.

## Private order results

When the gateway is started with the matching worker's response socket, each
command receives one result on the same TCP connection. The result is a
54-byte frame in big-endian order. A 52-byte
[private fill frame](api-rest-tcp.md#private-fill) can arrive before the
result or while an earlier order is resting. `client.receiveEvent()`
reads one complete event. Upgrade private-stream clients to handle both types. Compare the result's request ID with the
submitted request and deliver fill events to the order they identify.

```cpp
auto client = OrderClient::login(9000, credential);
client.submit(ClientNewLimitOrder{1, 0, OrderSide::Buy, 100, 10});
for (;;) {
  const auto event = client.receiveEvent();
  if (event.type == PrivateEventType::Fill) {
    onFill(event.asFill());
    continue;
  }
  onResult(event.asResult());
  break;
}
```

| Offset | Width | Field |
|---:|---:|---|
| 0 | 1 | Order result type `0x03` |
| 1 | 1 | Order action |
| 2 | 1 | Status |
| 3 | 1 | Rejection reason |
| 4 | 2 | Instrument ID |
| 6 | 8 | Client request ID |
| 14 | 8 | Exchange order ID |
| 22 | 8 | Ingress sequence |
| 30 | 8 | Filled quantity |
| 38 | 8 | Working quantity |
| 46 | 8 | Response timestamp, Unix epoch nanoseconds |

Status values 1 through 5 are Accepted, PartiallyFilled, Filled, Cancelled,
and Rejected. Reason values 0 through 3 are None, InvalidCommand,
UnknownOrder, and EngineRejected. See the
[matching gateway guide](matching-gateway.md) to start the response path.

## Future message framing

A future protocol version could use one type byte and a fixed size for each
regular message. For example, an acknowledgment could occupy 48 bytes and an
execution report 80 bytes. A variable-length book snapshot could carry a
four-byte big-endian payload length immediately after its type byte. Its
total frame size would be five bytes plus the payload length.

![Future per-type framing and an example of three TCP reads](diagrams/tcp-message-framing.svg)

In this example, the first read supplies 30 bytes of the acknowledgment.
The second read completes it, supplies the whole execution report, and
leaves three bytes of the snapshot header buffered. The third read
completes the length field and supplies all 120 payload bytes. The receiver
would validate the payload length against its configured maximum before
waiting for the payload. An unknown type would close the connection
because the parser could not determine the next frame boundary.

The examples describe a possible outbound protocol. Version 1 continues
to use the inbound format above, with the version at byte 0 and the order
action at byte 1. The [mixed-order benchmark](optimizations.md#mixed-tcp-orders-and-compact-frame-experiment)
records the earlier compact-frame trial.

## Run locally

Build the transport and run the two modes in separate terminals from the
project root. Use a private temporary directory for the control socket.
In the first terminal, run:

```sh
make order-transport
simx_control_dir=$(mktemp -d)
(umask 077; python3 -c 'import secrets; print(7, secrets.token_hex(32))' > "$simx_control_dir/credentials")
printf '%s\n' "$simx_control_dir"
./bin/order-transport receive "$simx_control_dir/control.sock"
```

In the second terminal, substitute the printed directory for `CONTROL_DIR`.

```sh
./bin/order-transport gateway CONTROL_DIR/control.sock 9000 CONTROL_DIR/credentials
```

In a third terminal, send an ALPHA limit buy:

```sh
python3 - CONTROL_DIR/credentials <<'PY'
from pathlib import Path
import socket
import struct
import sys

participant, token = Path(sys.argv[1]).read_text().split()
participant = int(participant)
auth = struct.pack("!B3xI8x32s", 1, participant, bytes.fromhex(token))
frame = struct.pack("!BBBBIH6xQQQQ", 1, 1, 1, 1, participant, 0, 1, 0, 100, 10)
with socket.create_connection(("127.0.0.1", 9000)) as client:
    client.sendall(auth)
    if client.recv(1) != b"\x01":
        raise SystemExit("Gateway login failed")
    client.sendall(frame)
PY
```

The receiver prints one record with an ingress sequence and receive timestamp.
The Unix socket is used for the SHM descriptor handoff and peer lifetime.
Stopping the gateway lets the receiver drain the shared ring and exit.

## Experimental sharded gateway

The standard launcher uses the single-loop gateway. The sharded executable
supports two or three socket workers per partition.

```sh
make partition-services order-transport-sharded
python -m services.run_partitions CONFIG_JSON --gateway-workers 3
```

The flag selects the socket worker count for every partition in that
launcher invocation. `--sharded-gateway` is an alias for
`--gateway-workers 2`. Both executables use the existing TCP order
protocol and partition SHM channels. When starting the sharded executable
directly, supply the response control socket and optionally append the
worker count. The direct executable defaults to two workers.

The sharded gateway uses two or three socket-owning threads and one sequencer.
The sequencer preserves FIFO within each worker and chooses by gateway receive
timestamp among the queue heads it can already see. It assigns one ingress
sequence for the partition and routes each private result to its socket owner.
The sequencer pauses briefly after repeated empty turns. Socket workers can
sleep while waiting for a reply and wake when the sequencer publishes one.

[![Two socket workers offer FIFO heads to one sequencer. It takes the earlier visible head, forwards it to the matching worker, and routes the private reply to the original socket worker.](diagrams/sharded-gateway-queues.svg)](diagrams/sharded-gateway-queues.svg)

See the [single-node benchmark](optimizations.md#reducing-two-worker-gateway-cpu)
for the throughput, CPU, and reply-tail trade-offs. Run the experimental
integration check with `make run-sharded-gateway-test`.

## Verification

Run `make run-gateway-test` to check three TCP clients, fragmented and
coalesced frames, a full SHM queue, monotonic metadata, invalid-frame
isolation, login ACK and reject, participant binding, idle and partial-frame
deadlines, and accept recovery after a descriptor limit is reached.

Run `make run-gateway-benchmark` for warm TCP-to-SHM latency and throughput.
The [optimization history](optimizations.md) details the workload and timing boundaries.
