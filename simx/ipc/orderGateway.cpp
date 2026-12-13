#include "../include/ipc/orderGateway.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <memory>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <optional>
#include <poll.h>
#include <sched.h>
#include <stdexcept>
#include <sys/socket.h>
#include <system_error>
#include <unistd.h>
#include <utility>
#include <vector>

#ifdef SIMX_SHARDED_ORDER_GATEWAY
#include <atomic>
#include <future>
#include <thread>
#endif

namespace simx::ipc {
namespace {

using Clock = std::chrono::steady_clock;

constexpr std::uint8_t wireVersion = 1;
constexpr std::size_t frameSize = OrderFrame{}.size();
constexpr std::size_t commandsPerTurn = 8;
#ifdef SIMX_SHARDED_ORDER_GATEWAY
constexpr std::size_t acceptsPerTurn = 1;
#else
constexpr std::size_t acceptsPerTurn = 16;
#endif
constexpr short socketEvents = POLLIN | POLLHUP | POLLERR | POLLNVAL;

[[noreturn]] void socketError(const char *operation) {
  throw std::system_error(errno, std::generic_category(), operation);
}

class Socket {
public:
  explicit Socket(int fd) noexcept : fd_(fd) {}
  ~Socket() { if (fd_ >= 0) close(fd_); }
  Socket(Socket &&other) noexcept : fd_(other.release()) {}
  Socket &operator=(Socket &&other) noexcept {
    std::swap(fd_, other.fd_);
    return *this;
  }
  int get() const noexcept { return fd_; }
  int release() noexcept { return std::exchange(fd_, -1); }

private:
  int fd_;
};

void sendFrameBytes(int fd, const OrderFrame &frame) {
  std::size_t sent = 0;
  while (sent < frame.size()) {
    const auto count = send(fd, frame.data() + sent, frame.size() - sent, MSG_NOSIGNAL);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      if (count == 0) {
        errno = EPIPE;
      }
      socketError("Send TCP order frame");
    }
    sent += static_cast<std::size_t>(count);
  }
}

void enableNonblocking(int fd) {
  const auto flags = fcntl(fd, F_GETFL);
  if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
    socketError("Set nonblocking socket");
  }
}

template <std::size_t width>
std::uint64_t readBigEndian(const std::uint8_t *bytes, std::size_t offset) noexcept {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < width; ++i) {
    value = (value << 8) | bytes[offset + i];
  }
  return value;
}

template <std::size_t Size>
void writeBigEndian(std::array<std::uint8_t, Size> &frame, std::size_t offset, std::size_t width,
                    std::uint64_t value) noexcept {
  while (width != 0) {
    frame[offset + --width] = static_cast<std::uint8_t>(value);
    value >>= 8;
  }
}

std::uint32_t authenticate(const std::uint8_t *frame,
                           const std::vector<ParticipantCredential> &credentials) noexcept {
  if (frame[0] != wireVersion || readBigEndian<3>(frame, 1) != 0 ||
      readBigEndian<8>(frame, 8) != 0) {
    return 0;
  }

  const auto participant = static_cast<std::uint32_t>(readBigEndian<4>(frame, 4));
  const auto credential = std::lower_bound(credentials.begin(), credentials.end(), participant,
      [](const ParticipantCredential &entry, std::uint32_t id) {
        return entry.participantId < id;
      });
  if (credential == credentials.end() || credential->participantId != participant) {
    return 0;
  }

  std::uint8_t difference = 0;
  for (std::size_t i = 0; i < credential->token.size(); ++i) {
    difference |= credential->token[i] ^ frame[16 + i];
  }
  return difference == 0 ? participant : 0;
}

OrderResultFrame encodeEvent(const OrderEvent &event) noexcept {
  OrderResultFrame frame{};
  frame[0] = static_cast<std::uint8_t>(event.type);
  if (event.type == PrivateEventType::Fill) {
    const auto &fill = event.fill;
    frame[1] = static_cast<std::uint8_t>(event.side);
    writeBigEndian(frame, 2, 2, event.instrumentId);
    writeBigEndian(frame, 4, 8, fill.tradeId);
    writeBigEndian(frame, 12, 8, fill.orderId);
    writeBigEndian(frame, 20, 8, fill.priceUnits);
    writeBigEndian(frame, 28, 8, fill.quantity);
    writeBigEndian(frame, 36, 8, fill.ingressSequence);
    writeBigEndian(frame, 44, 8, fill.eventNs);
    return frame;
  }
  const auto result = event.asResult();
  frame[1] = static_cast<std::uint8_t>(result.action);
  frame[2] = static_cast<std::uint8_t>(result.status);
  frame[3] = static_cast<std::uint8_t>(result.rejectReason);
  writeBigEndian(frame, 4, 2, result.instrumentId);
  writeBigEndian(frame, 6, 8, result.requestId);
  writeBigEndian(frame, 14, 8, result.orderId);
  writeBigEndian(frame, 22, 8, result.ingressSequence);
  writeBigEndian(frame, 30, 8, result.filledQuantity);
  writeBigEndian(frame, 38, 8, result.workingQuantity);
  writeBigEndian(frame, 46, 8, result.responseNs);
  return frame;
}

struct ReplyQueue {
  static constexpr std::size_t maxFrames = 256;
  static constexpr std::size_t capacity = maxFrames * OrderResultFrame{}.size();
  std::array<std::uint8_t, capacity> bytes;
  std::size_t head = 0;
  std::size_t size = 0;
};

struct Client {
  Client(Socket &&input, Clock::time_point now, std::uint32_t session) noexcept
      : socket(std::move(input)), connectedAt(now), lastReadAt(now), sessionId(session) {}

  Socket socket;
  Clock::time_point connectedAt;
  Clock::time_point lastReadAt;
  std::optional<Clock::time_point> partialSince;
  std::array<std::uint8_t, commandsPerTurn * frameSize> bytes{};
  std::size_t used = 0;
  std::size_t consumed = 0;
  std::uint32_t participantId = 0;
  std::uint32_t sessionId;
  ParticipantSlot participantSlot = invalidParticipantSlot;
  std::unique_ptr<ReplyQueue> replies;
  std::uint8_t loginReply = 0;
  bool closed = false;

  std::size_t available() const noexcept { return used - consumed; }

  Clock::time_point deadline(const GatewayOptions &options) const noexcept {
    const auto idle = lastReadAt + options.idleTimeout;
    if (participantId == 0 || loginReply != 0) {
      return std::min(idle, connectedAt + options.partialFrameTimeout);
    }
    // A complete frame already held by the gateway can be waiting for SHM space.
    if (available() >= frameSize) {
      return Clock::time_point::max();
    }
    return partialSince ? std::min(idle, *partialSince + options.partialFrameTimeout) : idle;
  }

  bool flushLoginReply() noexcept {
    ssize_t count;
    do {
      count = send(socket.get(), &loginReply, sizeof(loginReply), MSG_NOSIGNAL);
    } while (count < 0 && errno == EINTR);
    if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      return false;
    }
    loginReply = 0;
    closed = count != 1 || participantId == 0;
    return !closed;
  }

  bool hasReplies() const noexcept { return replies && replies->size != 0; }

  void flushReplies() noexcept {
    auto &queue = *replies;
    while (queue.size != 0) {
      const auto available = std::min(queue.size, queue.capacity - queue.head);
      const auto count = send(socket.get(), queue.bytes.data() + queue.head,
                              available, MSG_NOSIGNAL);
      if (count < 0 && errno == EINTR) {
        continue;
      }
      if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        return;
      }
      if (count <= 0) {
        closed = true;
        return;
      }
      const auto sent = static_cast<std::size_t>(count);
      queue.head = (queue.head + sent) % queue.capacity;
      queue.size -= sent;
      if (queue.size == 0) {
        queue.head = 0;
      }
    }
  }

  void enqueueReply(const OrderEvent &event) {
    if (!replies) {
      replies = std::make_unique<ReplyQueue>();
    }
    auto &queue = *replies;
    const auto frame = encodeEvent(event);
    const auto size = event.type == PrivateEventType::Fill ? orderFillFrameSize
                                                           : frame.size();
    if (size > queue.capacity - queue.size) {
      flushReplies();
      if (closed || size > queue.capacity - queue.size) {
        closed = true;
        return;
      }
    }
    const auto tail = (queue.head + queue.size) % queue.capacity;
    const auto contiguous = std::min(size, queue.capacity - tail);
    std::memcpy(queue.bytes.data() + tail, frame.data(), contiguous);
    if (contiguous < size) {
      std::memcpy(queue.bytes.data(), frame.data() + contiguous,
                  size - contiguous);
    }
    queue.size += size;
  }

  void receive() {
    const auto unread = available();
    if (consumed > 0) {
      if (unread != 0) {
        std::memmove(bytes.data(), bytes.data() + consumed, unread);
      }
      used = unread;
      consumed = 0;
    }
    ssize_t count;
    do {
      count = recv(socket.get(), bytes.data() + used, bytes.size() - used, 0);
    } while (count < 0 && errno == EINTR);
    if (count > 0) {
      const auto read = static_cast<std::size_t>(count);
      lastReadAt = Clock::now();
      used += read;
      const auto oldTail = unread % frameSize;
      if (used % frameSize == 0) {
        partialSince.reset();
      } else if (oldTail == 0 || read >= frameSize - oldTail) {
        partialSince = lastReadAt;
      }
    } else if (count == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
      closed = true;
    }
  }
};

int waitTimeout(Clock::time_point deadline, Clock::time_point now) {
  if (deadline == Clock::time_point::max()) {
    return -1;
  }
  if (deadline <= now) {
    return 0;
  }
  const auto millis = std::chrono::ceil<std::chrono::milliseconds>(deadline - now).count();
  return static_cast<int>(std::min<decltype(millis)>(millis, std::numeric_limits<int>::max()));
}

int waitForEvents(pollfd *events, nfds_t count, int timeout) {
  int ready;
  do {
    ready = poll(events, count, timeout);
  } while (ready < 0 && errno == EINTR);
  if (ready < 0) {
    socketError("Poll gateway sockets");
  }
  return ready;
}

bool acceptClients(int listener, std::vector<Client> &clients, std::size_t maxClients,
                   std::uint32_t &lastSessionId, bool privateReplies) {
  for (std::size_t i = 0; i < acceptsPerTurn && clients.size() < maxClients; ++i) {
    const int fd = accept(listener, nullptr, nullptr);
    if (fd < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNABORTED) {
        return true;
      }
      if (errno == EINTR) {
        continue;
      }
      if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM) {
        return false;
      }
      socketError("Accept order client");
    }
    Socket client(fd);
    enableNonblocking(fd);
    if (privateReplies) {
      const int noDelay = 1;
      if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay)) < 0) {
        continue;
      }
    }
    if (lastSessionId == std::numeric_limits<std::uint32_t>::max()) {
      throw std::overflow_error("TCP order session IDs exhausted");
    }
    clients.emplace_back(std::move(client), Clock::now(), ++lastSessionId);
  }
  return true;
}

bool decodeOrderBytes(const std::uint8_t *frame, OrderCommand &command) noexcept {
  if (frame[0] != wireVersion || readBigEndian<6>(frame, 10) != 0) {
    return false;
  }

  const auto action = static_cast<OrderAction>(frame[1]);
  const auto side = static_cast<OrderSide>(frame[2]);
  const auto kind = static_cast<OrderKind>(frame[3]);
  if (action == OrderAction::New) {
    if ((side != OrderSide::Buy && side != OrderSide::Sell) ||
        (kind != OrderKind::Limit && kind != OrderKind::Market)) {
      return false;
    }
  } else if ((action != OrderAction::Cancel && action != OrderAction::Replace) ||
             frame[2] != 0 || frame[3] != 0) {
    return false;
  }

  command = {};
  command.action = action;
  command.side = side;
  command.kind = kind;
  command.participantId = static_cast<std::uint32_t>(readBigEndian<4>(frame, 4));
  command.instrumentId = static_cast<std::uint16_t>(readBigEndian<2>(frame, 8));
  command.requestId = readBigEndian<8>(frame, 16);
  command.orderId = readBigEndian<8>(frame, 24);
  command.priceTicks = readBigEndian<8>(frame, 32);
  command.quantity = readBigEndian<8>(frame, 40);
  return true;
}

} // namespace

OrderFrame encodeOrderAuthFrame(std::uint32_t participantId, const OrderToken &token) noexcept {
  OrderFrame frame{};
  frame[0] = wireVersion;
  writeBigEndian(frame, 4, 4, participantId);
  std::copy(token.begin(), token.end(), frame.begin() + 16);
  return frame;
}

OrderFrame encodeOrderFrame(std::uint32_t participantId, const ClientNewLimitOrder &order) noexcept {
  OrderCommand command{};
  command.requestId = order.requestId;
  command.instrumentId = order.instrumentId;
  command.participantId = participantId;
  command.action = OrderAction::New;
  command.side = order.side;
  command.kind = OrderKind::Limit;
  command.priceTicks = order.priceTicks;
  command.quantity = order.quantity;
  return encodeOrderFrame(command);
}

OrderFrame encodeOrderFrame(std::uint32_t participantId, const ClientNewMarketOrder &order) noexcept {
  OrderCommand command{};
  command.requestId = order.requestId;
  command.instrumentId = order.instrumentId;
  command.participantId = participantId;
  command.action = OrderAction::New;
  command.side = order.side;
  command.kind = OrderKind::Market;
  command.quantity = order.quantity;
  return encodeOrderFrame(command);
}

OrderFrame encodeOrderFrame(std::uint32_t participantId, const ClientCancelOrder &order) noexcept {
  OrderCommand command{};
  command.requestId = order.requestId;
  command.instrumentId = order.instrumentId;
  command.participantId = participantId;
  command.action = OrderAction::Cancel;
  command.orderId = order.orderId;
  return encodeOrderFrame(command);
}

OrderFrame encodeOrderFrame(std::uint32_t participantId, const ClientReplaceOrder &order) noexcept {
  OrderCommand command{};
  command.requestId = order.requestId;
  command.instrumentId = order.instrumentId;
  command.participantId = participantId;
  command.action = OrderAction::Replace;
  command.orderId = order.orderId;
  command.priceTicks = order.priceTicks;
  command.quantity = order.quantity;
  return encodeOrderFrame(command);
}

OrderFrame encodeOrderFrame(const OrderCommand &command) noexcept {
  OrderFrame frame{};
  frame[0] = wireVersion;
  frame[1] = static_cast<std::uint8_t>(command.action);
  frame[2] = static_cast<std::uint8_t>(command.side);
  frame[3] = static_cast<std::uint8_t>(command.kind);
  writeBigEndian(frame, 4, 4, command.participantId);
  writeBigEndian(frame, 8, 2, command.instrumentId);
  writeBigEndian(frame, 16, 8, command.requestId);
  writeBigEndian(frame, 24, 8, command.orderId);
  writeBigEndian(frame, 32, 8, command.priceTicks);
  writeBigEndian(frame, 40, 8, command.quantity);
  return frame;
}

bool decodeOrderFrame(const OrderFrame &frame, OrderCommand &command) noexcept {
  return decodeOrderBytes(frame.data(), command);
}

OrderClient::OrderClient(int socket, std::uint32_t participantId) noexcept
    : socket_(socket), participantId_(participantId) {}

OrderClient::OrderClient(OrderClient &&other) noexcept
    : socket_(std::exchange(other.socket_, -1)), participantId_(other.participantId_) {}

OrderClient::~OrderClient() {
  if (socket_ >= 0) {
    close(socket_);
  }
}

OrderClient OrderClient::login(std::uint16_t port, const ParticipantCredential &credential) {
  Socket socketFd(socket(AF_INET, SOCK_STREAM, 0));
  if (socketFd.get() < 0) {
    socketError("Create TCP order client");
  }

  const int noDelay = 1;
  if (setsockopt(socketFd.get(), IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay)) < 0) {
    socketError("Set TCP_NODELAY on order client");
  }

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (connect(socketFd.get(), reinterpret_cast<const sockaddr *>(&address), sizeof(address)) < 0) {
    socketError("Connect to TCP order gateway");
  }

  sendFrameBytes(socketFd.get(), encodeOrderAuthFrame(credential.participantId, credential.token));
  LoginResponseType response{};
  ssize_t count;
  do {
    count = recv(socketFd.get(), &response, sizeof(response), 0);
  } while (count < 0 && errno == EINTR);
  if (count < 0) {
    socketError("Read order gateway login response");
  }
  if (count == 0) {
    throw std::runtime_error("Order gateway closed before replying to login");
  }
  if (response == LoginResponseType::Reject) {
    throw std::system_error(std::make_error_code(std::errc::permission_denied),
                            "Order gateway rejected login");
  }
  if (response != LoginResponseType::Ack) {
    throw std::runtime_error("Unknown order gateway login response");
  }
  return OrderClient(socketFd.release(), credential.participantId);
}

void OrderClient::submit(const ClientNewLimitOrder &order) {
  sendFrame(encodeOrderFrame(participantId_, order));
}

void OrderClient::submit(const ClientNewMarketOrder &order) {
  sendFrame(encodeOrderFrame(participantId_, order));
}

void OrderClient::cancel(const ClientCancelOrder &order) {
  sendFrame(encodeOrderFrame(participantId_, order));
}

void OrderClient::replace(const ClientReplaceOrder &order) {
  sendFrame(encodeOrderFrame(participantId_, order));
}

OrderEvent OrderClient::receiveEvent() try {
  const auto readMore = [&] {
    const auto available = replyEnd_ - replyBegin_;
    if (available != 0) {
      std::memmove(replies_.data(), replies_.data() + replyBegin_, available);
    }
    replyBegin_ = 0;
    replyEnd_ = available;
    ssize_t count;
    do {
      count = recv(socket_, replies_.data() + available,
                   replies_.size() - available, 0);
    } while (count < 0 && errno == EINTR);
    if (count < 0) {
      socketError("Read TCP private event");
    }
    if (count == 0) {
      throw std::runtime_error(
          "TCP order session closed before a complete private event");
    }
    replyEnd_ += static_cast<std::size_t>(count);
  };
  if (replyEnd_ == replyBegin_) {
    readMore();
  }
  const auto type = replies_[replyBegin_];
  if (type != orderResultType && type != orderFillType) {
    throw std::runtime_error("Unknown TCP private event type");
  }
  const auto size =
      type == orderFillType ? orderFillFrameSize : OrderResultFrame{}.size();
  while (replyEnd_ - replyBegin_ < size) {
    readMore();
  }
  const auto *frame = replies_.data() + replyBegin_;
  replyBegin_ += size;

  if (type == orderFillType) {
    return OrderEvent(OrderFill{
        readBigEndian<8>(frame, 4), readBigEndian<8>(frame, 12),
        readBigEndian<8>(frame, 20), readBigEndian<8>(frame, 28),
        readBigEndian<8>(frame, 36), readBigEndian<8>(frame, 44),
        participantId_, static_cast<std::uint16_t>(readBigEndian<2>(frame, 2)),
        static_cast<OrderSide>(frame[1]), 0});
  }

  OrderResult result{};
  result.participantId = participantId_;
  result.action = static_cast<OrderAction>(frame[1]);
  result.status = static_cast<ResponseStatus>(frame[2]);
  result.rejectReason = static_cast<RejectReason>(frame[3]);
  result.instrumentId = static_cast<std::uint16_t>(readBigEndian<2>(frame, 4));
  result.requestId = readBigEndian<8>(frame, 6);
  result.orderId = readBigEndian<8>(frame, 14);
  result.ingressSequence = readBigEndian<8>(frame, 22);
  result.filledQuantity = readBigEndian<8>(frame, 30);
  result.workingQuantity = readBigEndian<8>(frame, 38);
  result.responseNs = readBigEndian<8>(frame, 46);
  return OrderEvent(result);
} catch (...) {
  if (socket_ >= 0) {
    close(std::exchange(socket_, -1));
  }
  throw;
}

void OrderClient::sendFrame(const OrderFrame &frame) try {
  sendFrameBytes(socket_, frame);
} catch (...) {
  // A failed write can leave part of a frame on the stream.
  if (socket_ >= 0) {
    close(std::exchange(socket_, -1));
  }
  throw;
}

namespace {

void shareChannelDescriptor(int control, int fd, char token) {
  iovec payload{&token, 1};
  alignas(cmsghdr) std::array<unsigned char, CMSG_SPACE(sizeof(int))> ancillary{};
  msghdr message{};
  message.msg_iov = &payload;
  message.msg_iovlen = 1;
  message.msg_control = ancillary.data();
  message.msg_controllen = ancillary.size();
  auto *header = CMSG_FIRSTHDR(&message);
  header->cmsg_level = SOL_SOCKET;
  header->cmsg_type = SCM_RIGHTS;
  header->cmsg_len = CMSG_LEN(sizeof(int));
  std::memcpy(CMSG_DATA(header), &fd, sizeof(fd));

  ssize_t count;
  do {
    count = sendmsg(control, &message, MSG_NOSIGNAL);
  } while (count < 0 && errno == EINTR);
  if (count != 1) {
    socketError("Send SHM descriptor");
  }
}

Socket receiveChannelDescriptor(int control, char expectedToken) {
  char token{};
  iovec payload{&token, 1};
  alignas(cmsghdr) std::array<unsigned char, CMSG_SPACE(sizeof(int))> ancillary{};
  msghdr message{};
  message.msg_iov = &payload;
  message.msg_iovlen = 1;
  message.msg_control = ancillary.data();
  message.msg_controllen = ancillary.size();
  ssize_t count;
  do {
    count = recvmsg(control, &message, 0);
  } while (count < 0 && errno == EINTR);
  if (count < 0) {
    socketError("Receive SHM descriptor");
  }

  int received = -1;
  std::size_t descriptorCount = 0;
  for (auto *header = CMSG_FIRSTHDR(&message); header != nullptr;
       header = CMSG_NXTHDR(&message, header)) {
    if (header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_RIGHTS &&
        header->cmsg_len >= CMSG_LEN(sizeof(int))) {
      const auto size = (header->cmsg_len - CMSG_LEN(0)) / sizeof(int);
      for (std::size_t i = 0; i < size; ++i) {
        int fd;
        std::memcpy(&fd, CMSG_DATA(header) + i * sizeof(fd), sizeof(fd));
        if (descriptorCount++ == 0) {
          received = fd;
        } else {
          close(fd);
        }
      }
    }
  }
  Socket descriptor(received);
  if (count != 1 || token != expectedToken || (message.msg_flags & MSG_CTRUNC) != 0 ||
      descriptorCount != 1) {
    throw std::runtime_error("Expected one SHM descriptor on the control socket");
  }
  return descriptor;
}

} // namespace

void shareOrderChannel(int control, const OrderChannel &channel) {
  shareChannelDescriptor(control, channel.descriptor(), 'Q');
}

OrderChannel receiveOrderChannel(int control) {
  const auto descriptor = receiveChannelDescriptor(control, 'Q');
  return OrderChannel::attach(descriptor.get());
}

void shareOrderResponseChannel(int control, const OrderResponseChannel &channel) {
  shareChannelDescriptor(control, channel.descriptor(), 'R');
}

OrderResponseChannel receiveOrderResponseChannel(int control) {
  const auto descriptor = receiveChannelDescriptor(control, 'R');
  return OrderResponseChannel::attach(descriptor.get());
}

void shareMarketDataChannel(int control, const MarketDataChannel &channel) {
  shareChannelDescriptor(control, channel.descriptor(), 'M');
}

MarketDataChannel receiveMarketDataChannel(int control) {
  const auto descriptor = receiveChannelDescriptor(control, 'M');
  return MarketDataChannel::attach(descriptor.get());
}

int openOrderListener(std::uint16_t port) {
  Socket listener(socket(AF_INET, SOCK_STREAM, 0));
  if (listener.get() < 0) {
    socketError("Create TCP listener");
  }
  const int reuse = 1;
  if (setsockopt(listener.get(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
    socketError("Set SO_REUSEADDR");
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(listener.get(), reinterpret_cast<const sockaddr *>(&address), sizeof(address)) < 0 ||
      listen(listener.get(), SOMAXCONN) < 0) {
    socketError("Bind TCP order listener");
  }
  return listener.release();
}

#ifdef SIMX_SHARDED_ORDER_GATEWAY
namespace {

// The sequencer keeps the socket worker in the upper bits of the internal
// session ID. A two-worker gateway keeps its existing one-bit encoding.
template <std::size_t Workers>
constexpr unsigned workerShift = Workers == 2 ? 31 : 30;

template <std::size_t Workers>
constexpr std::uint32_t localSessionMask =
    (std::uint32_t{1} << workerShift<Workers>)-1;

template <std::size_t Workers>
using ClientCounts = std::array<std::atomic<std::size_t>, Workers>;

bool socketWorkerClosed(const pollfd &control) {
  if (!(control.revents & socketEvents)) {
    return false;
  }
  if (control.revents & (POLLERR | POLLHUP | POLLNVAL)) {
    return true;
  }
  std::array<char, 64> bytes;
  ssize_t received;
  do {
    received = recv(control.fd, bytes.data(), bytes.size(), MSG_DONTWAIT);
  } while (received < 0 && errno == EINTR);
  return received == 0 || (received < 0 && errno != EAGAIN && errno != EWOULDBLOCK);
}

template <std::size_t Workers>
void runSocketLoop(int listener, int control, OrderChannel &channel,
                   const std::vector<ParticipantCredential> &credentials,
                   const GatewayOptions &options,
                   OrderResponseChannel *responses, int responseControl,
                   const OrderChannel &roster, ClientCounts<Workers> &counts,
                   std::size_t shard, std::atomic<bool> &replyWake) {
#else
void runOrderGateway(int listener, int control, OrderChannel &channel,
                     const std::vector<ParticipantCredential> &credentials,
                     const GatewayOptions &options, OrderResponseChannel *responses,
                     int responseControl) {
#endif
  if (options.maxClients == 0 || options.idleTimeout.count() <= 0 ||
      options.partialFrameTimeout.count() <= 0 || options.acceptBackoff.count() <= 0 ||
      credentials.empty()) {
    throw std::invalid_argument("Gateway requires positive limits and participant credentials");
  }
  for (auto entry = credentials.begin(); entry != credentials.end(); ++entry) {
    const auto duplicate = std::find_if(credentials.begin(), entry, [&](const auto &previous) {
      return previous.participantId == entry->participantId || previous.token == entry->token;
    });
    if (entry->participantId == 0 || duplicate != entry ||
        std::all_of(entry->token.begin(), entry->token.end(), [](auto byte) { return byte == 0; })) {
      throw std::invalid_argument("Invalid or duplicate gateway credential");
    }
  }

  auto participants = credentials;
  std::sort(participants.begin(), participants.end(), [](const auto &left, const auto &right) {
    return left.participantId < right.participantId;
  });

#ifndef SIMX_SHARDED_ORDER_GATEWAY
  // Only the integrated gateway has an order-control peer that reads wake
  // bytes.
  if (responses) {
    enableOrderWake(channel);
  }
#endif
  const auto submit = [&](const OrderCommand &command) {
    if (!channel.trySend(command)) {
      return false;
    }
#ifndef SIMX_SHARDED_ORDER_GATEWAY
    if (responses && takeOrderWake(channel)) {
      const char wake = 1;
      ssize_t sent;
      do {
        sent = send(control, &wake, 1, MSG_DONTWAIT | MSG_NOSIGNAL);
      } while (sent < 0 && errno == EINTR);
      // A full socket already contains a wake byte. For other errors,
      // close the failed session through the gateway's normal error path.
      if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        socketError("Send matching-worker wake-up");
      }
    }
#endif
    return true;
  };

  enableNonblocking(listener);
  std::vector<Client> clients;
  clients.reserve(options.maxClients);
  std::vector<pollfd> events;
  events.reserve(options.maxClients + 3);
  std::optional<OrderCommand> pending;
  std::uint64_t sequence = 0;
  std::size_t outstanding = 0;
  std::uint32_t lastSessionId = 0;
  std::size_t firstClient = 0;
  auto acceptAfter = Clock::time_point::min();
  auto clientDeadline = Clock::time_point::max();
#ifdef SIMX_SHARDED_ORDER_GATEWAY
  std::size_t lastClientCount = 0;
  auto publishClientCount = [&] {
    if (clients.size() != lastClientCount) {
      lastClientCount = clients.size();
      counts[shard].store(lastClientCount, std::memory_order_relaxed);
    }
  };
#endif

  // The bounded drain leaves a turn for sockets even during a deep sweep.
  constexpr std::size_t repliesPerTurn = ReplyQueue::maxFrames;
  std::array<OrderEvent, repliesPerTurn> replyBatch;
  auto drainReplies = [&] {
    if (!responses) {
      return false;
    }
    std::array<Client *, repliesPerTurn> flush;
    std::size_t count = 0;
    constexpr std::size_t singleDrainLimit = commandsPerTurn * 8;
    const auto received = responses->tryReceive(
        replyBatch.data(), replyBatch.size(), singleDrainLimit);
    const auto route = [&](const OrderEvent &event) {
      if (event.type == PrivateEventType::Result) {
        --outstanding;
      }
      const auto client =
          std::lower_bound(clients.begin(), clients.end(), event.sessionId,
                           [](const Client &entry, std::uint32_t id) {
                             return entry.sessionId < id;
                           });
      if (client != clients.end() && client->sessionId == event.sessionId &&
          client->participantId == event.participantId && !client->closed) {
        if (!client->hasReplies()) {
          flush[count++] = &*client;
        }
        client->enqueueReply(event);
      }
    };
    bool worked = received != 0;
    if (worked) {
      for (std::size_t i = 0; i < received; ++i) {
        route(replyBatch[i]);
      }
    } else {
      OrderEvent event;
      for (std::size_t i = 0;
           i < singleDrainLimit && responses->tryReceive(event); ++i) {
        worked = true;
        route(event);
      }
    }
    for (std::size_t i = 0; i < count; ++i) {
      if (!flush[i]->closed) {
        flush[i]->flushReplies();
      }
    }
    return worked;
  };
  for (;;) {
    const auto now = Clock::now();
    if (now >= clientDeadline) {
      clients.erase(std::remove_if(clients.begin(), clients.end(), [&](const Client &client) {
                      return client.deadline(options) <= now;
                    }), clients.end());
#ifdef SIMX_SHARDED_ORDER_GATEWAY
      publishClientCount();
#endif
      firstClient = clients.empty() ? 0 : firstClient % clients.size();
      clientDeadline = Clock::time_point::max();
      for (const auto &client : clients) {
        clientDeadline = std::min(clientDeadline, client.deadline(options));
      }
    }

#ifdef SIMX_SHARDED_ORDER_GATEWAY
    const bool drained = drainReplies();
#else
    if (outstanding != 0) {
      drainReplies();
    }
#endif

    if (pending) {
      pollfd peers[]{{control, POLLIN, 0}, {responseControl, POLLIN, 0}};
#ifdef SIMX_SHARDED_ORDER_GATEWAY
      waitForEvents(peers, 2, 0);
      if (socketWorkerClosed(peers[0]) || peers[1].revents != 0) {
#else
      if (waitForEvents(peers, 2, 0) != 0) {
#endif
        return;
      }
      if (!submit(*pending)) {
        sched_yield();
        continue;
      }
      pending.reset();
    }

    events.clear();
    events.push_back({control, POLLIN, 0});
    const bool connectionAvailable = clients.size() < options.maxClients;
    const bool accepting = connectionAvailable && now >= acceptAfter;
    events.push_back({accepting ? listener : -1, POLLIN, 0});
    events.push_back({responseControl, POLLIN, 0});
    bool clientWorkPending = false;
    for (const auto &client : clients) {
      const short interest = client.loginReply != 0 ? POLLOUT
                           : client.hasReplies() ? POLLIN | POLLOUT : POLLIN;
      events.push_back({client.closed ? -1 : client.socket.get(), interest, 0});
      clientWorkPending |= client.closed || (client.loginReply == 0 && client.available() >= frameSize);
    }
    const auto nextWake = connectionAvailable && !accepting
                              ? std::min(acceptAfter, clientDeadline)
                              : clientDeadline;
#ifdef SIMX_SHARDED_ORDER_GATEWAY
    bool busy = clientWorkPending || drained;
    if (!busy) {
      replyWake.exchange(true, std::memory_order_acq_rel);
      busy = drainReplies();
    }
    const int readyCount = waitForEvents(events.data(), static_cast<nfds_t>(events.size()),
                                        busy ? 0 : waitTimeout(nextWake, now));
#else
    const int readyCount = waitForEvents(events.data(), static_cast<nfds_t>(events.size()),
                                        (clientWorkPending || outstanding != 0) ? 0 : waitTimeout(nextWake, now));
#endif
    if (readyCount == 0 && !clientWorkPending) {
      continue;
    }
#ifdef SIMX_SHARDED_ORDER_GATEWAY
    if (socketWorkerClosed(events[0]) || (events[2].revents & socketEvents)) {
#else
    if ((events[0].revents | events[2].revents) & socketEvents) {
#endif
      return;
    }
    if (events[1].revents & (POLLHUP | POLLERR | POLLNVAL)) {
      throw std::runtime_error("TCP order listener closed");
    }

    const auto observedAt = Clock::now();
    const auto count = clients.size();
    for (std::size_t i = 0, index = firstClient; i < count;
         ++i, index = index + 1 == count ? 0 : index + 1) {
      auto &client = clients[index];
      if (client.closed || client.deadline(options) <= observedAt) {
        client.closed = true;
        continue;
      }
      const auto ready = events[index + 3].revents;
      if (client.loginReply != 0) {
        if ((ready & (POLLHUP | POLLERR | POLLNVAL | POLLOUT)) == 0 ||
            !client.flushLoginReply()) {
          continue;
        }
      }
      if (client.hasReplies() && (ready & (POLLOUT | POLLERR | POLLHUP | POLLNVAL))) {
        client.flushReplies();
        if (client.closed) {
          continue;
        }
      }
      if (client.available() < frameSize) {
        if ((ready & socketEvents) == 0) {
          continue;
        }
        client.receive();
      }

      for (std::size_t frameCount = 0; frameCount < commandsPerTurn &&
           client.available() >= frameSize; ++frameCount) {
        const auto *frame = client.bytes.data() + client.consumed;
        client.consumed += frameSize;
        if (client.participantId == 0) {
          client.participantId = authenticate(frame, participants);
          if (client.participantId != 0) {
#ifdef SIMX_SHARDED_ORDER_GATEWAY
            client.participantSlot = findParticipantSlot(roster, client.participantId);
#else
            client.participantSlot = findParticipantSlot(channel, client.participantId);
#endif
          }
          client.loginReply = static_cast<std::uint8_t>(
              client.participantId == 0 ? LoginResponseType::Reject : LoginResponseType::Ack);
          if (!client.flushLoginReply()) {
            break;
          }
          continue;
        }

        const auto receivedAt = Clock::now();
        OrderCommand command;
        if (!decodeOrderBytes(frame, command) || command.participantId != client.participantId) {
          client.closed = true;
          break;
        }
        command.participantSlot = client.participantSlot;
        command.ingressSequence = ++sequence;
        command.sessionId = client.sessionId;
        outstanding += responses != nullptr;
        command.gatewayReceiveNs = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(receivedAt.time_since_epoch()).count());
        if (!submit(command)) {
          pending = command;
          break;
        }
      }
      if (pending) {
        firstClient = index + 1;
        break;
      }
    }
    if (!pending && count != 0) {
      ++firstClient;
    }
    clients.erase(std::remove_if(clients.begin(), clients.end(),
                                 [](const Client &client) { return client.closed; }),
                  clients.end());
    firstClient = clients.empty() ? 0 : firstClient % clients.size();

#ifdef SIMX_SHARDED_ORDER_GATEWAY
    publishClientCount();
    if (!pending && (events[1].revents & POLLIN) &&
        std::all_of(counts.begin(), counts.end(), [&](const auto &count) {
          return clients.size() <= count.load(std::memory_order_relaxed);
        })) {
      if (lastSessionId >= localSessionMask<Workers>) {
        throw std::overflow_error("TCP shard session IDs exhausted");
      }
      if (!acceptClients(listener, clients, options.maxClients, lastSessionId, responses != nullptr)) {
        acceptAfter = Clock::now() + options.acceptBackoff;
      }
      publishClientCount();
    }
#else
    if (!pending && (events[1].revents & POLLIN) &&
        !acceptClients(listener, clients, options.maxClients, lastSessionId, responses != nullptr)) {
      acceptAfter = Clock::now() + options.acceptBackoff;
    }
#endif
    clientDeadline = Clock::time_point::max();
    for (const auto &client : clients) {
      clientDeadline = std::min(clientDeadline, client.deadline(options));
    }
  }
}

#ifdef SIMX_SHARDED_ORDER_GATEWAY
#include "shardedGateway.inc"
#endif

} // namespace simx::ipc
