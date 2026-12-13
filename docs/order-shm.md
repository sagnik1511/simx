# Shared-memory order transport

[Co-located client API](api-colo.md)

The local order transport carries New, Cancel, and Replace commands from one
sender process to one receiver process. It can be built and exercised
independently of the matching engine.

## Set up a channel

1. The receiver creates and initializes an `OrderChannel`. It passes the
   borrowed descriptor from `descriptor()` to the sender using a local Unix
   socket and `SCM_RIGHTS`.
2. The sender calls `OrderChannel::attach(fd)` with the received descriptor.
   Attach validates the mapping size and protocol version. The sender can close
   the received descriptor after attaching because the channel owns a duplicate.
3. The sender calls `trySend(command)`. The receiver polls
   `tryReceive(command)`. The endpoints must have matching builds of the
   native ABI and use one producer and one consumer for the lifetime of a ring.

The backing POSIX shared-memory object is unlinked at creation. It stays
available via the descriptor and mappings until the last reference closes.
Create a fresh channel when replacing an endpoint. A send acknowledges enqueue
only. It conveys no order acceptance or execution outcome.
[POSIX shared memory on Linux](https://man7.org/linux/man-pages/man3/shm_open.3.html) ·
[macOS shared-memory reference](https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/shm_open.2.html)

## Send and receive

The ring has 1,024 slots of 64 bytes. Each record contains a request ID, an
exchange order ID, participant and instrument IDs, integer price ticks and
quantity, the order action, and optional ingress sequence and gateway receive
time in nanoseconds. New uses side and order kind. Cancel and Replace identify
a live order by its exchange order ID. Keep unused wire fields zero. The
transport preserves the SHM fields verbatim.

The order ring also carries the partition's roster, initialized before
descriptor handoff. On successful login the TCP gateway caches the participant's
16-bit slot and stamps it onto each command. A configured matching worker
requires the slot to identify the command's participant and uses it to update
account rows on fills. The standalone worker accepts commands with the default
unset slot. The order ring uses SHM ABI version 4. Restart both order processes
together when upgrading.

```cpp
#include "simx/include/ipc/orderChannel.hpp"

using namespace simx::ipc;

// Sender, after receiving the descriptor.
auto sender = OrderChannel::attach(fd);
OrderCommand command{};
command.requestId = 1;
command.participantId = 7;
command.instrumentId = 0;
command.action = OrderAction::New;
command.side = OrderSide::Buy;
command.kind = OrderKind::Limit;
command.priceTicks = 100;
command.quantity = 10;
const bool enqueued = sender.trySend(command);

// Receiver, using the channel it created.
OrderCommand received{};
const bool available = receiver.tryReceive(received);
```

`trySend` returns false when the ring is full. Retry or report backpressure
at the sender. `tryReceive` returns false when the ring is empty. A successful
receive yields a copy of the record, allowing the sender to reuse its slot.

### How slots are reused

The read and write positions advance independently. The ring masks each
position to select a physical slot. In the four-slot example, the consumer
copies A, then the producer can write E into slot 0. The next read starts
at slot 1 and reaches E after the older records.

[![A four-slot FIFO ring fills with A to D. The consumer copies A, and the producer reuses slot zero for E. The read order becomes B, C, D, E.](diagrams/shm-ring-wrap.svg)](diagrams/shm-ring-wrap.svg)

## Verify the transport

Run from the repository root.

```sh
make run-shm-test
```

The test checks empty and full queues, FIFO order through wraparound,
incompatible descriptors, and 50,000 commands across two processes. The test
uses a socket pair for descriptor handoff and sends all order records over SHM.

## TCP gateway

The [TCP gateway](order-gateway.md) accepts multiple client connections and
publishes their complete commands through one writer on the SHM ring.

The [matching gateway](matching-gateway.md) consumes the order ring and
publishes a correlated result to a second SPSC ring for each command.

The private result ring and the public market data ring have distinct shared
memory type tags. Each has 1,024 slots of 64 bytes. The matching gateway
[guide](matching-gateway.md) describes their records and consumers.

The [public TCP distributor](market-data.md) is the sole public-ring consumer
in TCP feed mode. It reads the quote snapshot and sequence watermark stored
alongside the event ring. Use matching builds for the public publisher and
consumer. The public ring uses a separate ABI version.
