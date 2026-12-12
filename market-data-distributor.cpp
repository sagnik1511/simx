#include "simx/include/ipc/orderGateway.hpp"
#include "simx/include/services/partitionConfig.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sched.h>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <system_error>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

using namespace simx::ipc;
using Bytes = std::vector<std::uint8_t>;

enum class FeedType : std::uint8_t {
  Trade = 1, Quote = 2, SnapshotBegin = 3, SnapshotQuote = 4, SnapshotEnd = 5, Gap = 6
};

constexpr std::size_t eventsPerTurn = 64;
constexpr std::size_t subscriberLimit = 256;
constexpr std::size_t pendingLimit = 64 * 1024;
constexpr short errorEvents = POLLHUP | POLLERR | POLLNVAL;

[[noreturn]] void socketError(const char *operation) {
  throw std::system_error(errno, std::generic_category(), operation);
}

class Socket {
public:
  explicit Socket(int fd) : fd_(fd) {
    if (fd < 0) {
      socketError("Open market data socket");
    }
  }
  Socket(const Socket &) = delete;
  Socket(Socket &&other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  Socket &operator=(Socket &&other) noexcept {
    std::swap(fd_, other.fd_);
    return *this;
  }
  ~Socket() { if (fd_ >= 0) close(fd_); }
  int get() const noexcept { return fd_; }

private:
  int fd_;
};

bool enableNonblocking(int fd) {
  const int flags = fcntl(fd, F_GETFL);
  return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

template <std::size_t Width>
void append(Bytes &bytes, std::uint64_t value) {
  for (std::size_t i = Width; i != 0; --i) {
    bytes.push_back(static_cast<std::uint8_t>(value >> ((i - 1) * 8)));
  }
}

void appendEvent(Bytes &bytes, FeedType type, const MarketData &event,
                 std::uint64_t sequence, std::uint16_t instrument) {
  bytes.push_back(static_cast<std::uint8_t>(type));
  append<8>(bytes, sequence);
  append<8>(bytes, event.eventNs);
  append<2>(bytes, instrument);
  append<8>(bytes, event.price);
  append<8>(bytes, event.quantity);
  if (type != FeedType::Trade) {
    append<8>(bytes, event.askPrice);
    append<8>(bytes, event.askQuantity);
  }
}

void appendMarker(Bytes &bytes, FeedType type, std::uint64_t sequence) {
  bytes.push_back(static_cast<std::uint8_t>(type));
  append<8>(bytes, sequence);
}

void appendSnapshot(Bytes &bytes, const QuoteSnapshot &snapshot,
                    const std::vector<std::uint16_t> &instruments) {
  appendMarker(bytes, FeedType::SnapshotBegin, snapshot.sequence);
  for (const auto instrument : instruments) {
    appendEvent(bytes, FeedType::SnapshotQuote, snapshot.quotes[instrument], snapshot.sequence,
                instrument);
  }
  appendMarker(bytes, FeedType::SnapshotEnd, snapshot.sequence);
}

struct Subscriber {
  explicit Subscriber(Socket &&connection) : socket(std::move(connection)) {}

  Socket socket;
  Bytes pending;
  std::size_t offset = 0;
  bool closed = false;

  std::size_t sendAvailable(const std::uint8_t *data, std::size_t size) {
    ssize_t count;
    do {
      count = send(socket.get(), data, size, MSG_NOSIGNAL);
    } while (count < 0 && errno == EINTR);
    if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      return 0;
    }
    if (count <= 0) {
      closed = true;
      return 0;
    }
    return static_cast<std::size_t>(count);
  }

  void enqueue(const Bytes &batch) {
    if (closed || batch.empty()) {
      return;
    }

    std::size_t sent = 0;
    if (pending.empty()) {
      sent = sendAvailable(batch.data(), batch.size());
      if (closed || sent == batch.size()) {
        return;
      }
    }
    const auto remaining = batch.size() - sent;
    if (remaining > pendingLimit - (pending.size() - offset)) {
      closed = true;
      return;
    }
    if (pending.size() + remaining > pendingLimit) {
      pending.erase(pending.begin(), pending.begin() + offset);
      offset = 0;
    }
    pending.insert(pending.end(), batch.begin() + sent, batch.end());
  }

  void flush() {
    offset += sendAvailable(pending.data() + offset, pending.size() - offset);
    if (offset == pending.size()) {
      pending.clear();
      offset = 0;
    }
  }
};

Socket connectMarket(const char *path) {
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  const auto size = std::strlen(path);
  if (size == 0 || size >= sizeof(address.sun_path)) {
    throw std::invalid_argument("Invalid market data control socket path");
  }
  std::memcpy(address.sun_path, path, size + 1);
  Socket socketFd(socket(AF_UNIX, SOCK_STREAM, 0));
  if (connect(socketFd.get(), reinterpret_cast<const sockaddr *>(&address), sizeof(address)) < 0) {
    socketError("Connect to matching gateway public ring");
  }
  return socketFd;
}

void broadcast(std::vector<Subscriber> &subscribers, const Bytes &batch) {
  for (auto &subscriber : subscribers) {
    subscriber.enqueue(batch);
  }
}

void acceptSubscribers(int listener, std::vector<Subscriber> &subscribers, const Bytes &snapshot) {
  for (std::size_t i = 0; i < 16 && subscribers.size() < subscriberLimit; ++i) {
    const int fd = accept(listener, nullptr, nullptr);
    if (fd < 0) {
      if (errno == EINTR) {
        continue;
      }
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNABORTED) {
        return;
      }
      socketError("Accept market data subscriber");
    }

    Socket socketFd(fd);
    const int noDelay = 1;
    if (!enableNonblocking(fd) ||
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay)) < 0) {
      continue;
    }
    auto &subscriber = subscribers.emplace_back(std::move(socketFd));
    subscriber.enqueue(snapshot);
  }
}

bool drainNotifications(int control) {
  std::array<std::uint8_t, 64> bytes{};
  ssize_t count;
  do {
    count = recv(control, bytes.data(), bytes.size(), MSG_DONTWAIT);
  } while (count > 0 || (count < 0 && errno == EINTR));
  if (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    socketError("Read public feed wake-up");
  }
  return count == 0;
}

void distribute(int control, int listener, MarketDataChannel &market,
                const std::vector<std::uint16_t> &instruments) {
  std::vector<Subscriber> subscribers;
  subscribers.reserve(subscriberLimit);
  std::vector<pollfd> events;
  events.reserve(subscriberLimit + 2);

  using Clock = std::chrono::steady_clock;
  constexpr auto socketInterval = std::chrono::microseconds(25);
  constexpr auto coalesceInterval = std::chrono::microseconds(12);
  constexpr std::size_t batchLimit = eventsPerTurn * 51;
  auto nextSocketCheck = Clock::time_point::min();
  auto flushAt = Clock::time_point::max();
  Bytes batch;
  batch.reserve(2 * batchLimit);
  Bytes snapshotBytes;
  snapshotBytes.reserve(batchLimit);
  const auto flushLive = [&] {
    broadcast(subscribers, batch);
    batch.clear();
    flushAt = Clock::time_point::max();
  };
  QuoteSnapshot view{};
  std::uint64_t recoverThrough = 0;
  bool upstreamClosed = false;
  for (;;) {
    bool empty = false;
    const bool fanout = subscribers.size() >= 2;
    const auto now = fanout ? Clock::now() : Clock::time_point::min();
    if (recoverThrough == 0) {
      // Read the committed watermark before testing whether the ring is empty.
      // The producer commits after attempting to enqueue every event through it.
      const auto watermark = marketWatermark(market);
      for (std::size_t i = 0; i < eventsPerTurn; ++i) {
        MarketData event;
        if (!market.tryReceive(event)) {
          empty = true;
          if (watermark > view.sequence) {
            recoverThrough = watermark;
          }
          break;
        }
        if (event.sequence <= view.sequence) {
          continue;
        }
        if (event.sequence != view.sequence + 1) {
          recoverThrough = event.sequence;
          break;
        }

        view.sequence = event.sequence;
        if (batch.empty()) {
          flushAt = now + coalesceInterval;
        }
        switch (event.type) {
        case MarketEventType::Trade:
          appendEvent(batch, FeedType::Trade, event, event.sequence, event.instrumentId);
          break;
        case MarketEventType::Quote:
          view.quotes.at(event.instrumentId) = event;
          appendEvent(batch, FeedType::Quote, event, event.sequence, event.instrumentId);
          break;
        default:
          throw std::runtime_error("Unexpected market data record type");
        }
      }
    }
    if (!batch.empty() && (!fanout || batch.size() >= batchLimit ||
                            now >= flushAt || upstreamClosed || recoverThrough != 0)) {
      flushLive();
    }

    if (recoverThrough != 0) {
      QuoteSnapshot snapshot;
      if (tryReadQuoteSnapshot(market, snapshot) && snapshot.sequence >= recoverThrough) {
        snapshotBytes.clear();
        appendMarker(snapshotBytes, FeedType::Gap, view.sequence + 1);
        append<8>(snapshotBytes, snapshot.sequence);
        appendSnapshot(snapshotBytes, snapshot, instruments);
        broadcast(subscribers, snapshotBytes);
        view = snapshot;
        recoverThrough = 0;
        empty = false;
      } else if (upstreamClosed) {
        throw std::runtime_error("Market publisher closed before committing its snapshot");
      }
    }

    if (fanout && now < nextSocketCheck && !upstreamClosed) {
      continue;
    }
    nextSocketCheck = now + socketInterval;

    events.clear();
    events.push_back({control, POLLIN, 0});
    const bool accepting = !upstreamClosed && recoverThrough == 0 &&
                           subscribers.size() < subscriberLimit;
    events.push_back({accepting ? listener : -1, POLLIN, 0});
    for (const auto &subscriber : subscribers) {
      const short interest = subscriber.pending.empty() ? POLLIN : POLLIN | POLLOUT;
      events.push_back({subscriber.closed ? -1 : subscriber.socket.get(), interest, 0});
    }

    const bool canWait = subscribers.size() == 1 && empty && recoverThrough == 0 &&
                         !upstreamClosed;
    const bool armed = canWait && armMarketWake(market, view.sequence);
    int ready;
    do {
      ready = poll(events.data(), static_cast<nfds_t>(events.size()), armed ? 1 : 0);
    } while (ready < 0 && errno == EINTR);
    if (armed) {
      disarmMarketWake(market);
    }
    if (ready < 0 || (events[1].revents & errorEvents)) {
      if (ready < 0) {
        socketError("Poll public market data sockets");
      }
      throw std::runtime_error("Public market data listener closed");
    }
    for (std::size_t i = 0; i < subscribers.size(); ++i) {
      auto &subscriber = subscribers[i];
      const auto interest = events[i + 2].revents;
      if (interest & (POLLIN | errorEvents)) {
        // This feed only sends data. Read readiness means EOF or client data.
        subscriber.closed = true;
      } else if ((interest & POLLOUT) && !subscriber.pending.empty()) {
        subscriber.flush();
      }
    }
    subscribers.erase(std::remove_if(subscribers.begin(), subscribers.end(),
                                      [](const Subscriber &s) { return s.closed; }),
                       subscribers.end());

    if (upstreamClosed && empty && recoverThrough == 0) {
      return;
    }
    if ((events[0].revents & POLLIN) && drainNotifications(control)) {
      upstreamClosed = true;
    }
    upstreamClosed |= (events[0].revents & errorEvents) != 0;
    if (!upstreamClosed && (events[1].revents & POLLIN)) {
      // The joining snapshot already contains any live records in this batch.
      flushLive();
      snapshotBytes.clear();
      appendSnapshot(snapshotBytes, view, instruments);
      acceptSubscribers(listener, subscribers, snapshotBytes);
    }
    if (!canWait && (empty || recoverThrough != 0) && batch.empty()) {
      sched_yield();
    }
  }
}

} // namespace

int main(int argc, char **argv) try {
  if (argc != 3 && argc != 4) {
    std::cerr << "Usage: " << argv[0] << " PUBLIC_SOCKET TCP_PORT [INSTRUMENT_IDS]\n";
    return 1;
  }
  const std::string_view portText(argv[2]);
  std::uint16_t port = 0;
  const auto parsed = std::from_chars(portText.data(), portText.data() + portText.size(), port);
  if (parsed.ec != std::errc{} || parsed.ptr != portText.data() + portText.size()) {
    throw std::invalid_argument("Expected a market data TCP port in the range 0..65535");
  }

  std::vector<std::uint16_t> instruments;
  if (argc == 4) {
    instruments = simx::parseIds<std::uint16_t>(argv[3], 0, INSTRUMENT_REGISTRY_SIZE - 1);
  } else {
    for (std::uint16_t i = 0; i < INSTRUMENT_REGISTRY_SIZE; ++i) {
      instruments.push_back(i);
    }
  }
  Socket listener(openOrderListener(port));
  if (!enableNonblocking(listener.get())) {
    socketError("Set nonblocking market data listener");
  }
  sockaddr_in address{};
  socklen_t size = sizeof(address);
  if (getsockname(listener.get(), reinterpret_cast<sockaddr *>(&address), &size) < 0) {
    socketError("Read market data listening address");
  }
  auto control = connectMarket(argv[1]);
  auto market = receiveMarketDataChannel(control.get());
  std::cout << "Market data listening on 127.0.0.1:" << ntohs(address.sin_port) << std::endl;
  distribute(control.get(), listener.get(), market, instruments);
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';
  return 1;
}
