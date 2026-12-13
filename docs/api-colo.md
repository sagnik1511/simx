# Co-located shared-memory API

[Client API reference](api-reference.md) · [REST and TCP](api-rest-tcp.md)

A same-host process can act as a partition's order producer and private
result consumer. It needs Unix control socket access and a matching native
build of SIMX. This is a trusted endpoint. The order ring accepts a
participant ID supplied by its producer. Use the authenticated TCP gateway
for independent clients that should only submit as their own participant.

## Attach to a matching worker

The worker creates the rings and hands their descriptors to local peers
over Unix sockets using `SCM_RIGHTS`. Use one producer and one consumer per
ring. The co-located process takes the TCP order gateway's place on the
command and private response rings. To serve multiple strategies from one
partition, have one trusted process serialize commands and dispatch results
to its local clients. The standard partition launcher starts the TCP
gateway as the endpoint owner. In a co-located deployment, start the
matching worker with dedicated control paths and connect your process
in place of that gateway.

| Attach order | Control socket | C++ helper | Your role |
| ---: | --- | --- | --- |
| 1, if a public socket was configured | `PUBLIC_SOCKET` | `receiveMarketDataChannel(fd)` | One public event consumer. The TCP distributor can own this socket instead. |
| 2 | `RESPONSE_SOCKET` | `receiveOrderResponseChannel(fd)` | Read private events with `tryReceive(event)`. |
| 3 | `ORDER_SOCKET` | `receiveOrderChannel(fd)` | Publish commands with `trySend(command)`. |

Attach order matters because the worker hands off descriptors in this
sequence. Keep the control connections open for the session. The receive
helpers attach the mappings and retain their own shared-memory descriptors.
For an already delivered shared-memory descriptor, the corresponding
`SharedRing::attach(fd)` maps and validates the ring directly.

## Native order and result records

Include `simx/include/ipc/orderGateway.hpp` for the handoff helpers and
`simx/include/ipc/orderChannel.hpp` for the records. Each ring has 1,024 slots
and each native record is 64 bytes. Use the C++ structures from the same
build as the worker. The [transport guide](order-shm.md) describes
backpressure, descriptor ownership, and the order ring ABI.

| Field | What the order producer supplies |
| --- | --- |
| `requestId`, `sessionId` | Your command correlation and local session tag. The worker echoes both. |
| `participantId`, `participantSlot` | A nonzero participant ID. With a configured worker, resolve its slot once using `findParticipantSlot(orders, participantId)` and fail setup if it returns `simx::invalidParticipantSlot`. The standalone `run` worker accepts the default unset slot. |
| `instrumentId` | Numeric instrument ID configured for this partition. If REST is available, contract lookup returns it. |
| `action` | `OrderAction::New`, `Cancel`, or `Replace`. |
| `side`, `kind` | For New, `OrderSide::Buy` or `Sell` and `OrderKind::Limit` or `Market`. Leave these zero for Cancel and Replace. |
| `orderId` | Zero for New. The exchange-assigned live ID for Cancel or Replace. |
| `priceTicks`, `quantity` | Limit New and Replace supply both. Price is in unsigned wire units and must be a multiple of `tick_size`. Market New supplies quantity and leaves price zero. Cancel leaves both zero. |
| `ingressSequence`, `gatewayReceiveNs` | Producer-assigned sequence and receive timestamp. A gateway-compatible producer uses one increasing sequence per partition and a local monotonic timestamp in nanoseconds. The worker consumes FIFO and echoes the sequence. |
| `reserved` | Zero. |

`OrderResult` echoes the request, participant, instrument, action, session,
and ingress sequence. It includes the assigned or targeted order ID,
status, rejection reason, filled and working quantities, and `responseNs`
in Unix epoch nanoseconds. The
[private result semantics](api-reference.md#private-result-semantics) also
apply to the TCP API. Read each 64-byte `OrderEvent` and check its type
before calling `asResult()` or `asFill()`. `OrderFill` carries the same
[raw execution fields as TCP](api-rest-tcp.md#private-fill), plus the
recipient's participant and session IDs. The response ring ABI changed
with these tagged records. Build both SHM endpoints together.

`trySend` returning false means the ring is full and this command was not
enqueued. Drain fills and results while waiting for space. `tryReceive`
returning false means the private ring is empty at that instant. A full
private ring can stall the matching worker. Drain pending events before
closing the controls when ending a session.

## Order commands

Every command uses the native `OrderCommand` layout. The binary TCP
layout is documented separately. An example request sequence for ALPHA
uses instrument ID 0 and a nonzero participant ID assigned to the producer.
These prices assume the standalone worker's default one-unit step.
For configured instruments, use the [contract price grid](api-rest.md#authentication-and-formats).

| Operation | `action` | Fields to set in addition to the shared identifiers |
| --- | --- | --- |
| New limit | `New` | `side = Buy`, `kind = Limit`, `priceTicks = 100`, `quantity = 10` |
| New market | `New` | `side = Buy`, `kind = Market`, `quantity = 2` |
| Replace | `Replace` | `orderId` from the New result, `priceTicks = 101`, `quantity = 8` |
| Cancel | `Cancel` | `orderId` from the New result |

Start from a zero-initialized command and set the fields for the operation.
For each request, use the matching worker’s
[private result and rejection codes](api-reference.md#private-result-semantics).
A return value of false from `trySend` is queue backpressure. A
`Rejected` result comes from matching after the command was enqueued.

## Run a C++ order cycle

Build and start a standalone worker in a private temporary directory.
This example uses an empty book and omits the optional public channel.

```sh
make matching-gateway
control_dir=$(mktemp -d /tmp/simx-colo.XXXXXX)
printf '%s\n' "$control_dir"
./bin/matching-gateway run "$control_dir/orders" "$control_dir/responses" \
  20261213 "$control_dir/ltp"
```

Save the following as `/tmp/simx-colo-orders.cpp`. It submits an ALPHA buy,
replaces its price and size, then cancels it. Each step waits for the
result before using the exchange order ID.

```cpp
#include "simx/include/ipc/orderGateway.hpp"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

using namespace simx::ipc;
using Clock = std::chrono::steady_clock;

class Control {
public:
  int fd;

  explicit Control(const char *path) {
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (std::strlen(path) >= sizeof(addr.sun_path)) {
      throw std::runtime_error("Control socket path is too long");
    }
    std::strcpy(addr.sun_path, path);
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
      throw std::system_error(errno, std::generic_category(), "socket");
    }
    if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0) {
      const int error = errno;
      close(fd);
      throw std::system_error(error, std::generic_category(), "connect");
    }
  }

  Control(const Control &) = delete;
  Control &operator=(const Control &) = delete;
  ~Control() { close(fd); }
};

int main(int argc, char **argv) try {
  if (argc != 3) {
    throw std::runtime_error("Usage: simx-colo-orders RESPONSE_SOCKET ORDER_SOCKET");
  }

  Control replyControl(argv[1]);
  auto replies = receiveOrderResponseChannel(replyControl.fd);
  Control orderControl(argv[2]);
  auto orders = receiveOrderChannel(orderControl.fd);

  auto roundTrip = [&](OrderCommand command, std::uint64_t sequence,
                       ResponseStatus expected) {
    command.requestId = sequence;
    command.ingressSequence = sequence;
    command.gatewayReceiveNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now().time_since_epoch()).count();
    command.participantId = 7;
    command.instrumentId = 0;
    command.sessionId = 1;
    if (!orders.trySend(command)) {
      throw std::runtime_error("Order ring full");
    }

    const auto deadline = Clock::now() + std::chrono::seconds(5);
    OrderEvent event{};
    while (Clock::now() < deadline) {
      if (!replies.tryReceive(event)) {
        std::this_thread::yield();
        continue;
      }
      if (event.type == PrivateEventType::Fill) {
        const auto fill = event.asFill();
        std::cout << "Fill " << fill.tradeId << " at raw price " << fill.priceUnits << '\n';
        continue;
      }
      const auto result = event.asResult();
      if (result.requestId != command.requestId || result.sessionId != command.sessionId ||
          result.status != expected) {
        throw std::runtime_error("Unexpected matching result");
      }
      return result;
    }
    throw std::runtime_error("Reply timed out. Order outcome is unknown.");
  };

  OrderCommand add{};
  add.action = OrderAction::New;
  add.side = OrderSide::Buy;
  add.kind = OrderKind::Limit;
  add.priceTicks = 100;
  add.quantity = 10;
  const auto accepted = roundTrip(add, 1, ResponseStatus::Accepted);

  OrderCommand replace{};
  replace.action = OrderAction::Replace;
  replace.orderId = accepted.orderId;
  replace.priceTicks = 101;
  replace.quantity = 8;
  roundTrip(replace, 2, ResponseStatus::Accepted);

  OrderCommand cancel{};
  cancel.action = OrderAction::Cancel;
  cancel.orderId = accepted.orderId;
  roundTrip(cancel, 3, ResponseStatus::Cancelled);
  std::cout << "Created, replaced, and cancelled order " << accepted.orderId << '\n';
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';
  return 1;
}
```

From the repository root, set `control_dir` in a second terminal to the
path printed by the first. Build and run the example.

```sh
c++ -std=c++17 -O2 -pthread -I. /tmp/simx-colo-orders.cpp \
  simx/ipc/orderChannel.cpp simx/ipc/orderGateway.cpp \
  -o /tmp/simx-colo-orders
/tmp/simx-colo-orders "$control_dir/responses" "$control_dir/orders"
```

Start a fresh worker for another run. Closing the control connections
ends this standalone session after its replies have been read.

## Public events

A process that owns the optional public endpoint reads `MarketData` records
with `tryReceive`. The Trade record uses `price` and `quantity`. Quote
uses those fields for the bid and uses `askPrice` and `askQuantity` for the
ask. Zero quantity marks an empty side. Each record carries `instrumentId`,
`sequence`, and `eventNs` in Unix epoch nanoseconds.

Track sequence gaps. Use `marketWatermark` to detect dropped events even
when the ring is empty, and retry `tryReadQuoteSnapshot` if it returns
false while the publisher updates its snapshot. Discard live records at or
below the installed snapshot sequence when resuming. A quote snapshot
restores the best prices and quantities. For missed trades, query
[history when configured](api-rest.md#historical-reads).
