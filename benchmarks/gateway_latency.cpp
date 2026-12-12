#include "simx/include/ipc/orderGateway.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <exception>
#include <iomanip>
#include <iostream>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sched.h>
#include <stdexcept>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace simx::ipc;
using Clock = std::chrono::steady_clock;
constexpr std::size_t clientCount = 24;
constexpr std::size_t groupSize = 16;
constexpr std::size_t batches = 256;
constexpr std::size_t window = clientCount * groupSize;
constexpr std::uint64_t burstStart = 1'000'000;

std::uint64_t nowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
      Clock::now().time_since_epoch()).count();
}
void require(bool condition, const char *reason) {
  if (!condition) {
    throw std::runtime_error(reason);
  }
}
class Fd {
public:
  explicit Fd(int fd) : fd_(fd) { require(fd >= 0, "Descriptor creation"); }
  Fd(Fd &&other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  ~Fd() { reset(); }
  int get() const noexcept { return fd_; }
  void reset() noexcept { if (fd_ >= 0) close(std::exchange(fd_, -1)); }
private:
  int fd_;
};
void sendAll(int fd, const void *buffer, std::size_t bytes) {
  auto *position = static_cast<const char *>(buffer);
  while (bytes != 0) {
    const auto n = send(fd, position, bytes, MSG_NOSIGNAL);
    if (n < 0 && errno == EINTR) continue;
    require(n > 0, "Local TCP send");
    position += n;
    bytes -= static_cast<std::size_t>(n);
  }
}

OrderToken token(std::uint32_t participant) {
  OrderToken value{};
  value[0] = static_cast<std::uint8_t>(participant);
  value[31] = 119;
  return value;
}
std::vector<ParticipantCredential> credentials() {
  std::vector<ParticipantCredential> participants;
  for (std::uint32_t i = 1; i <= clientCount; ++i) {
    participants.push_back({i, token(i)});
  }
  return participants;
}

Fd connectClient(const sockaddr_in &address, std::uint32_t participant) {
  Fd socketFd(socket(AF_INET, SOCK_STREAM, 0));
  int option = 1;
  require(setsockopt(socketFd.get(), IPPROTO_TCP, TCP_NODELAY, &option, sizeof(option)) == 0,
          "Set TCP_NODELAY on benchmark client");
  timeval timeout{5, 0};
  require(setsockopt(socketFd.get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0,
          "Set send deadline");
  require(setsockopt(socketFd.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0,
          "Set login response deadline");
  require(connect(socketFd.get(), reinterpret_cast<const sockaddr *>(&address),
                  sizeof(address)) == 0, "Connect to loopback gateway");
  const auto auth = encodeOrderAuthFrame(participant, token(participant));
  sendAll(socketFd.get(), auth.data(), auth.size());
  LoginResponseType response{};
  ssize_t received;
  do {
    received = recv(socketFd.get(), &response, sizeof(response), 0);
  } while (received < 0 && errno == EINTR);
  require(received == 1 && response == LoginResponseType::Ack, "Receive benchmark login ACK");
  return socketFd;
}

OrderCommand makeCommand(std::uint32_t participant, std::uint64_t request, bool mixed) {
  OrderCommand command{};
  command.requestId = request;
  command.participantId = participant;
  command.instrumentId = static_cast<std::uint16_t>(request ^ (request >> 16));
  command.action = mixed ? static_cast<OrderAction>(1 + request % 3) : OrderAction::New;
  if (command.action == OrderAction::New) {
    command.side = request & 1 ? OrderSide::Buy : OrderSide::Sell;
    command.kind = request & 2 ? OrderKind::Limit : OrderKind::Market;
  } else {
    command.orderId = 0x0102'0304'0506'0708ull + request;
  }
  if (command.action != OrderAction::Cancel) {
    command.priceTicks = 0x0001'0203'0405ull + request;
    command.quantity = 0x0010'2030'4050ull + request;
  }
  return command;
}

OrderFrame makeFrame(std::uint32_t participant, std::uint64_t request, bool mixed = false) {
  const auto command = makeCommand(participant, request, mixed);
  return encodeOrderFrame(command);
}

void verifyOrder(const OrderCommand &order, std::uint32_t participant,
                 std::uint64_t request, bool mixed) {
  const auto expected = makeCommand(participant, request, mixed);
  require(order.requestId == expected.requestId && order.participantId == expected.participantId &&
              order.action == expected.action && order.instrumentId == expected.instrumentId &&
              order.orderId == expected.orderId && order.priceTicks == expected.priceTicks &&
              order.quantity == expected.quantity && order.side == expected.side &&
              order.kind == expected.kind,
          "Decoded order differs");
}

struct Arrival {
  OrderCommand order;
  std::uint64_t observedNs;
};

Arrival receive(OrderChannel &queue) {
  OrderCommand command{};
  const auto deadline = Clock::now() + std::chrono::seconds(6);
  unsigned int polls = 0;
  while (!queue.tryReceive(command)) {
    if ((++polls & 4095) == 0) {
      require(Clock::now() < deadline, "Timed out receiving a loopback order");
    }
  }
  return {command, nowNs()};
}

struct Measurements {
  explicit Measurements(std::size_t size) {
    endToEnd.reserve(size);
    gatewayToRing.reserve(size);
  }
  std::vector<std::uint64_t> endToEnd;
  std::vector<std::uint64_t> gatewayToRing;
  std::uint64_t elapsedNs = 0;

  void add(std::uint64_t start, const Arrival &received) {
    require(start != 0 && received.observedNs >= received.order.gatewayReceiveNs &&
            received.order.gatewayReceiveNs >= start, "Inconsistent local monotonic clock");
    endToEnd.push_back(received.observedNs - start);
    gatewayToRing.push_back(received.observedNs - received.order.gatewayReceiveNs);
  }

  void print(const char *name) {
    auto stats = [](std::vector<std::uint64_t> &values) {
      std::sort(values.begin(), values.end());
      const auto count = values.size() - 1;
      std::cout << values[count * 50 / 100] << ',' << values[count * 99 / 100]
                << ',' << values[count * 999 / 1000] << ',' << values.back() << ',';
    };
    std::cout << name << ',' << endToEnd.size() << ',';
    stats(endToEnd);
    stats(gatewayToRing);
    std::cout << std::fixed << std::setprecision(1)
              << endToEnd.size() * 1e9 / elapsedNs << '\n';
  }
};

void sequential(const sockaddr_in &address, OrderChannel &queue, bool mixed) {
  constexpr std::size_t count = 20'000;
  auto client = connectClient(address, 1);
  for (std::size_t i = 0; i < 1000; ++i) {
    auto frame = makeFrame(1, i + 1);
    sendAll(client.get(), frame.data(), frame.size());
    require(receive(queue).order.requestId == i + 1, "Warmup order differs");
  }
  std::vector<OrderFrame> frames;
  frames.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    frames.push_back(makeFrame(1, i + 1001, mixed));
  }
  Measurements measurements(count);
  const auto startRun = nowNs();
  for (std::size_t i = 0; i < count; ++i) {
    const auto &frame = frames[i];
    const auto start = nowNs();
    sendAll(client.get(), frame.data(), frame.size());
    auto arrival = receive(queue);
    verifyOrder(arrival.order, 1, i + 1001, mixed);
    measurements.add(start, arrival);
  }
  measurements.elapsedNs = nowNs() - startRun;
  measurements.print("persistent-1");
}

void burst(const sockaddr_in &address, OrderChannel &queue, bool mixed) {
  const std::size_t count = window * batches;
  std::vector<Fd> clients;
  for (std::size_t i = 0; i < clientCount; ++i) {
    clients.push_back(connectClient(address, static_cast<std::uint32_t>(i + 1)));
    auto primer = makeFrame(static_cast<std::uint32_t>(i + 1), i + 1);
    sendAll(clients.back().get(), primer.data(), primer.size());
    require(receive(queue).order.participantId == i + 1, "Burst client warmup differs");
  }

  struct Group {
    std::array<std::uint8_t, groupSize * OrderFrame{}.size()> bytes{};
    std::size_t size = 0;
  };
  std::vector<Group> groups(clientCount * batches);
  for (std::size_t group = 0; group < groups.size(); ++group) {
    const auto client = group % clientCount;
    for (std::size_t i = 0; i < groupSize; ++i) {
      const auto frame = makeFrame(static_cast<std::uint32_t>(client + 1),
                                   burstStart + group * groupSize + i, mixed);
      auto &batch = groups[group];
      std::copy_n(frame.data(), frame.size(), batch.bytes.data() + batch.size);
      batch.size += frame.size();
    }
  }

  std::vector<std::atomic<std::uint64_t>> sentNs(groups.size());
  for (auto &timestamp : sentNs) timestamp.store(0, std::memory_order_relaxed);
  std::vector<bool> seen(count);
  std::atomic<std::size_t> consumed{0};
  std::atomic<bool> stop{false};
  std::atomic<bool> startWriter{false};
  std::exception_ptr writerFailure;
  Measurements measurements(count);
  std::thread writer([&] {
    try {
      while (!startWriter.load(std::memory_order_acquire)) sched_yield();
      for (std::size_t group = 0; group < groups.size(); ++group) {
        while (group * groupSize >= consumed.load(std::memory_order_acquire) + window) {
          if (stop.load(std::memory_order_relaxed)) return;
          sched_yield();
        }
        sentNs[group].store(nowNs(), std::memory_order_release);
        const auto &batch = groups[group];
        sendAll(clients[group % clientCount].get(), batch.bytes.data(), batch.size);
      }
    } catch (...) {
      writerFailure = std::current_exception();
    }
  });

  const auto startRun = nowNs();
  startWriter.store(true, std::memory_order_release);
  try {
    for (std::size_t i = 0; i < count; ++i) {
      const auto arrival = receive(queue);
      require(arrival.order.requestId >= burstStart, "Unexpected burst request");
      const auto index = arrival.order.requestId - burstStart;
      require(index < count && !seen[index], "Duplicate or unexpected burst request");
      verifyOrder(arrival.order, static_cast<std::uint32_t>((index / groupSize) % clientCount + 1),
                  burstStart + index, mixed);
      seen[index] = true;
      measurements.add(sentNs[index / groupSize].load(std::memory_order_acquire), arrival);
      consumed.store(i + 1, std::memory_order_release);
    }
  } catch (...) {
    stop.store(true, std::memory_order_relaxed);
    writer.join();
    if (writerFailure) std::rethrow_exception(writerFailure);
    throw;
  }
  measurements.elapsedNs = nowNs() - startRun;
  writer.join();
  if (writerFailure) std::rethrow_exception(writerFailure);
  measurements.print("burst-24");
}

void newConnections(const sockaddr_in &address, OrderChannel &queue) {
  constexpr std::size_t count = 1200;
  Measurements measurements(count);
  const auto startRun = nowNs();
  for (std::size_t i = 0; i < count; ++i) {
    const auto frame = makeFrame(1, i + 1);
    const auto start = nowNs();
    auto client = connectClient(address, 1);
    sendAll(client.get(), frame.data(), frame.size());
    auto arrival = receive(queue);
    require(arrival.order.requestId == i + 1, "Connection probe order differs");
    measurements.add(start, arrival);
  }
  measurements.elapsedNs = nowNs() - startRun;
  measurements.print("fresh-connection");
}

void reap(pid_t child, bool stop) {
  if (stop) kill(child, SIGTERM);
  int status = 0;
  rusage usage{};
  pid_t result;
  do {
    result = wait4(child, &status, 0, &usage);
  } while (result < 0 && errno == EINTR);
  require(stop || (result == child && WIFEXITED(status) && WEXITSTATUS(status) == 0),
          "Gateway child exit");
  if (!stop) {
    const auto seconds = [](timeval value) {
      return value.tv_sec + value.tv_usec / 1e6;
    };
    std::cerr << "gateway CPU seconds (user + system): "
              << seconds(usage.ru_utime) + seconds(usage.ru_stime) << '\n';
  }
}
} // namespace

int main(int argc, char **argv) try {
  const auto option = argc == 2 ? std::string_view(argv[1]) : std::string_view{};
  const bool fresh = option == "--fresh";
  const bool mixed = option == "--mixed";
  require(argc == 1 || fresh || mixed, "Usage: gateway_latency [--fresh|--mixed]");
  std::cout << "workload,count,e2e_p50_ns,e2e_p99_ns,e2e_p999_ns,e2e_max_ns,"
               "gateway_p50_ns,gateway_p99_ns,gateway_p999_ns,gateway_max_ns,orders_per_second\n";
  Fd listener(openOrderListener(0));
  sockaddr_in address{};
  socklen_t length = sizeof(address);
  require(getsockname(listener.get(), reinterpret_cast<sockaddr *>(&address), &length) == 0,
          "Resolve assigned loopback port");

  int connected[2];
  require(socketpair(AF_UNIX, SOCK_STREAM, 0, connected) == 0, "Create control socket");
  Fd parentControl(connected[0]);
  Fd childControl(connected[1]);
  const auto child = fork();
  require(child >= 0, "Fork the local gateway");
  if (child == 0) {
    parentControl.reset();
    try {
      auto channel = receiveOrderChannel(childControl.get());
      runOrderGateway(listener.get(), childControl.get(), channel, credentials());
    } catch (const std::exception &error) {
      std::cerr << error.what() << '\n';
      _exit(1);
    }
    _exit(0);
  }

  childControl.reset();
  listener.reset();
  try {
    auto channel = OrderChannel::create();
    shareOrderChannel(parentControl.get(), channel);
    sequential(address, channel, mixed);
    burst(address, channel, mixed);
    if (fresh) newConnections(address, channel);
  } catch (...) {
    parentControl.reset();
    reap(child, true);
    throw;
  }
  parentControl.reset();
  reap(child, false);
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';
  return 1;
}
