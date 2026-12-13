#include "simx/include/ipc/orderChannel.hpp"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <sched.h>
#include <signal.h>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

using namespace simx::ipc;
using Clock = std::chrono::steady_clock;

void require(bool condition, const char *description) {
  if (!condition) {
    throw std::runtime_error(description);
  }
}

OrderCommand makeCommand(std::uint64_t index) {
  OrderCommand command{};
  command.requestId = index + 1;
  command.ingressSequence = index + 1;
  command.gatewayReceiveNs = 100 + index;
  command.participantId = 7;
  command.instrumentId = static_cast<std::uint16_t>(index % 5);
  if (index % 3 == 0) {
    command.action = OrderAction::New;
    command.side = OrderSide::Buy;
    command.kind = OrderKind::Limit;
    command.priceTicks = 100 + index;
    command.quantity = 10;
  } else if (index % 3 == 1) {
    command.action = OrderAction::Replace;
    command.orderId = index;
    command.priceTicks = 101 + index;
    command.quantity = 5;
  } else {
    command.action = OrderAction::Cancel;
    command.orderId = index - 1;
  }
  return command;
}

bool equals(const OrderCommand &actual, const OrderCommand &expected) {
  return actual.requestId == expected.requestId && actual.orderId == expected.orderId &&
         actual.priceTicks == expected.priceTicks && actual.quantity == expected.quantity &&
         actual.ingressSequence == expected.ingressSequence &&
         actual.gatewayReceiveNs == expected.gatewayReceiveNs &&
         actual.participantId == expected.participantId &&
         actual.instrumentId == expected.instrumentId && actual.action == expected.action &&
         actual.side == expected.side && actual.kind == expected.kind &&
         actual.reserved == expected.reserved;
}

void testFullAndWraparound() {
  auto receiver = OrderChannel::create();
  auto sender = OrderChannel::attach(receiver.descriptor());
  OrderCommand received{};
  require(!receiver.tryReceive(received), "New queue should be empty");

  for (std::uint64_t batch = 0; batch < 3; ++batch) {
    const auto first = batch * OrderChannel::capacity;
    for (std::size_t i = 0; i < OrderChannel::capacity; ++i) {
      require(sender.trySend(makeCommand(first + i)), "Queue should accept its full capacity");
    }
    require(!sender.trySend(makeCommand(first + OrderChannel::capacity)),
            "Full queue should backpressure the sender");
    for (std::size_t i = 0; i < OrderChannel::capacity; ++i) {
      require(receiver.tryReceive(received) && equals(received, makeCommand(first + i)),
              "Queue should preserve FIFO after wrapping");
    }
    require(!receiver.tryReceive(received), "Drained queue should be empty");
  }
}

void testPrivateBatch() {
  auto receiver = OrderResponseChannel::create();
  auto sender = OrderResponseChannel::attach(receiver.descriptor());
  constexpr auto capacity = OrderResponseChannel::capacity;
  std::vector<OrderEvent> input;
  input.reserve(capacity * 2);
  for (std::uint64_t i = 0; i < capacity * 2; ++i) {
    if (i % 2 == 0) {
      input.emplace_back(OrderFill{i, i + 100, i + 200, 1, i + 1, i + 300, 7, 3,
                                   OrderSide::Sell, 12});
    } else {
      OrderResult result{};
      result.ingressSequence = i + 1;
      result.sessionId = 12;
      input.emplace_back(result);
    }
  }

  std::vector<OrderEvent> received(capacity * 2);
  require(receiver.tryReceive(received.data(), capacity) == 0, "Empty batch");
  require(sender.trySend(input.data(), capacity - 3) == capacity - 3,
          "Seed the ring");
  require(receiver.tryReceive(received.data(), capacity, capacity - 2) == 0,
          "A short batch leaves the available records queued");
  const auto firstRead = receiver.tryReceive(received.data(), capacity - 5);
  require(firstRead == capacity - 5, "Receive a prefix and leave two enqueued");
  const auto nextWrite = capacity - 3;
  const auto written = sender.trySend(input.data() + nextWrite, capacity);
  require(written == capacity - 2,
          "Accept the fitting prefix across the ring wrap");
  require(!sender.trySend(input[nextWrite + written]),
          "Full-ring backpressure");
  require(receiver.tryReceive(received.data() + firstRead, capacity) ==
              capacity,
          "Read the full ring across the wrap");
  const auto count = firstRead + capacity;
  for (std::size_t i = 0; i < count; ++i) {
    const auto &event = received[i];
    require(event.type == input[i].type && event.sessionId == 12,
            "Private event type and route");
    if (event.type == PrivateEventType::Fill) {
      const auto fill = event.asFill();
      require(fill.tradeId == i && fill.orderId == i + 100 &&
                  fill.priceUnits == i + 200 && fill.ingressSequence == i + 1 &&
                  fill.side == OrderSide::Sell,
              "Batched SHM keeps raw fill data and order");
    } else {
      require(event.asResult().ingressSequence == i + 1,
              "Results stay ordered through the wrap");
    }
  }
  require(receiver.tryReceive(received.data(), capacity) == 0,
          "Batched drain leaves the ring empty");
}

void testOrderWake() {
  auto consumer = OrderChannel::create();
  auto producer = OrderChannel::attach(consumer.descriptor());
  require(!armOrderWake(consumer),
          "Direct SHM order producers do not opt into wake-ups");
  enableOrderWake(producer);
  require(armOrderWake(consumer), "An empty order ring can arm a wake-up");
  require(producer.trySend(makeCommand(0)),
          "Publish a command while the receiver is armed");
  require(takeOrderWake(producer),
          "The producer owes a wake for the first queued command");
  require(producer.trySend(makeCommand(1)),
          "Publish another command before draining");
  require(!takeOrderWake(producer),
          "One wake suffices for both queued commands");
  require(!armOrderWake(consumer), "Already pending commands prevent blocking");
  OrderCommand command{};
  require(consumer.tryReceive(command) && equals(command, makeCommand(0)),
          "Read first woken command");
  require(consumer.tryReceive(command) && equals(command, makeCommand(1)),
          "Read second woken command");
  require(armOrderWake(consumer), "An empty command ring can rearm");
  require(takeOrderWake(producer), "The next wake is armed independently");
}

void testMarketWake() {
  auto publisher = MarketDataChannel::create();
  auto reader = MarketDataChannel::attach(publisher.descriptor());

  require(armMarketWake(reader, 0), "The idle market reader can arm a wake-up");
  MarketData event{};
  event.sequence = 1;
  event.type = MarketEventType::Quote;
  require(publisher.trySend(event), "Publish a live quote");
  require(commitMarketData(publisher, 1, &event), "An armed reader needs a wake-up");

  require(!armMarketWake(reader, 0), "Already-published records prevent sleeping");
  MarketData received{};
  require(reader.tryReceive(received) && received.sequence == 1, "Drain the live quote");
  require(armMarketWake(reader, 1), "The reader can rearm after draining the ring");
  disarmMarketWake(reader);
  require(!commitMarketData(publisher, 2, nullptr), "A disarmed reader needs no wake-up");
  require(!armMarketWake(reader, 1), "A new watermark prevents sleep even if its records were dropped");

  require(armMarketWake(reader, 2), "The reader can arm after handling a gap");
  require(commitMarketData(publisher, 3, nullptr), "A watermark advance can also wake the reader");
}

void testInvalidDescriptor() {
  const int fd = open("/dev/null", O_RDWR);
  require(fd >= 0, "Opening incompatible test descriptor");
  bool rejected = false;
  try {
    OrderChannel::attach(fd);
  } catch (const std::invalid_argument &) {
    rejected = true;
  }
  close(fd);
  require(rejected, "Attaching incompatible descriptor should fail");
}

// The socket is used only for passing the initialized mapping descriptor.
void sendDescriptor(int socket, int fd) {
  char token = 'Q';
  iovec payload{&token, 1};
  alignas(cmsghdr) std::array<unsigned char, CMSG_SPACE(sizeof(int))> control{};
  msghdr message{};
  message.msg_iov = &payload;
  message.msg_iovlen = 1;
  message.msg_control = control.data();
  message.msg_controllen = control.size();
  auto *header = CMSG_FIRSTHDR(&message);
  header->cmsg_level = SOL_SOCKET;
  header->cmsg_type = SCM_RIGHTS;
  header->cmsg_len = CMSG_LEN(sizeof(fd));
  std::memcpy(CMSG_DATA(header), &fd, sizeof(fd));
  require(sendmsg(socket, &message, 0) == 1, "Sending the mapping descriptor");
}

int receiveDescriptor(int socket) {
  char token{};
  iovec payload{&token, 1};
  alignas(cmsghdr) std::array<unsigned char, CMSG_SPACE(sizeof(int))> control{};
  msghdr message{};
  message.msg_iov = &payload;
  message.msg_iovlen = 1;
  message.msg_control = control.data();
  message.msg_controllen = control.size();
  require(recvmsg(socket, &message, 0) == 1 && token == 'Q' &&
              (message.msg_flags & MSG_CTRUNC) == 0,
          "Receiving the mapping descriptor");
  const auto *header = CMSG_FIRSTHDR(&message);
  require(header && header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_RIGHTS &&
              header->cmsg_len == CMSG_LEN(sizeof(int)), "Expected one mapping descriptor");

  int fd;
  std::memcpy(&fd, CMSG_DATA(header), sizeof(fd));
  return fd;
}

void testTwoProcesses() {
  constexpr std::uint64_t count = 50'000;
  int sockets[2];
  require(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0, "Creating bootstrap sockets");
  const auto child = fork();
  if (child < 0) {
    close(sockets[0]);
    close(sockets[1]);
    throw std::runtime_error("Forking the sender");
  }

  if (child == 0) {
    close(sockets[0]);
    try {
      const int fd = receiveDescriptor(sockets[1]);
      close(sockets[1]);
      auto sender = OrderChannel::attach(fd);
      close(fd);
      const auto deadline = Clock::now() + std::chrono::seconds(10);
      for (std::uint64_t i = 0; i < count; ++i) {
        const auto command = makeCommand(i);
        while (!sender.trySend(command)) {
          require(Clock::now() < deadline, "Timed out waiting for queue capacity");
          sched_yield();
        }
      }
    } catch (const std::exception &error) {
      std::cerr << error.what() << '\n';
      _exit(1);
    }
    _exit(0);
  }

  close(sockets[1]);
  try {
    // The mapping does not exist at fork. The child must attach via the socket.
    auto receiver = OrderChannel::create();
    sendDescriptor(sockets[0], receiver.descriptor());
    const auto deadline = Clock::now() + std::chrono::seconds(10);
    for (std::uint64_t i = 0; i < count; ++i) {
      OrderCommand command{};
      while (!receiver.tryReceive(command)) {
        require(Clock::now() < deadline, "Timed out receiving orders");
        sched_yield();
      }
      require(equals(command, makeCommand(i)), "Cross-process order differs");
    }
  } catch (...) {
    close(sockets[0]);
    kill(child, SIGTERM);
    while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {}
    throw;
  }
  close(sockets[0]);
  int status;
  pid_t finished;
  do {
    finished = waitpid(child, &status, 0);
  } while (finished < 0 && errno == EINTR);
  require(finished == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "Sender should exit successfully");
  std::cout << "Received " << count << " New, Cancel and Replace commands in FIFO order\n";
}

} // namespace

int main() try {
  testFullAndWraparound();
  testInvalidDescriptor();
  testMarketWake();
  testOrderWake();
  testPrivateBatch();
  testTwoProcesses();
  std::cout << "SHM order transport checks passed\n";
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';
  return 1;
}
