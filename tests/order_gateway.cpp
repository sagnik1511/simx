#include "simx/include/ipc/orderGateway.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdexcept>
#include <system_error>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace simx::ipc;
using Clock = std::chrono::steady_clock;

void require(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

class Fd {
public:
  explicit Fd(int fd) : fd_(fd) { require(fd >= 0, "Open descriptor"); }
  Fd(const Fd &) = delete;
  ~Fd() { reset(); }
  int get() const noexcept { return fd_; }
  void reset() noexcept {
    if (fd_ >= 0) {
      close(fd_);
      fd_ = -1;
    }
  }

private:
  int fd_;
};

void sendAll(int fd, const std::uint8_t *bytes, std::size_t size) {
  while (size != 0) {
    const ssize_t sent = send(fd, bytes, size, MSG_NOSIGNAL);
    if (sent < 0 && errno == EINTR) {
      continue;
    }
    require(sent > 0, "Send TCP frames");
    bytes += sent;
    size -= static_cast<std::size_t>(sent);
  }
}

OrderFrame order(std::uint32_t participant, std::uint64_t request,
                 OrderAction action = OrderAction::New) {
  switch (action) {
  case OrderAction::New:
    return encodeOrderFrame(participant, ClientNewLimitOrder{request, 3, OrderSide::Buy, 50'000, 10});
  case OrderAction::Cancel:
    return encodeOrderFrame(participant, ClientCancelOrder{request, 3, 12});
  case OrderAction::Replace:
    return encodeOrderFrame(participant, ClientReplaceOrder{request, 3, 12, 50'001, 5});
  }
  throw std::logic_error("Unexpected fixture action");
}

void sendFrame(int fd, const OrderFrame &frame) {
  sendAll(fd, frame.data(), frame.size());
}

OrderToken testToken(std::uint8_t value) {
  OrderToken token;
  token.fill(value);
  return token;
}

void requireLoginReply(int fd, LoginResponseType expected) {
  pollfd events{fd, POLLIN, 0};
  require(poll(&events, 1, 1000) > 0, "Login response arrives");
  LoginResponseType reply{};
  require(recv(fd, &reply, sizeof(reply), MSG_DONTWAIT) == 1 && reply == expected,
          "Login response has the expected type byte");
}

void authenticateClient(int fd, std::uint8_t value) {
  sendFrame(fd, encodeOrderAuthFrame(value, testToken(value)));
  requireLoginReply(fd, LoginResponseType::Ack);
}

void requireClosed(int fd, int timeout, const char *message) {
  pollfd events{fd, POLLIN, 0};
  require(poll(&events, 1, timeout) > 0, message);
  char byte;
  const auto received = recv(fd, &byte, sizeof(byte), MSG_DONTWAIT);
  require(received == 0 || (received < 0 && errno == ECONNRESET), message);
}

int connectClient(const sockaddr_in &address) {
  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  require(fd >= 0, "Create TCP client");
  if (connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0) {
    close(fd);
    throw std::runtime_error("Connect to test gateway");
  }
  const int noDelay = 1;
  if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay)) < 0) {
    close(fd);
    throw std::runtime_error("Set test client TCP_NODELAY");
  }
  return fd;
}

OrderCommand receive(OrderChannel &channel, const char *timeout = "Timed out waiting for gateway order") {
  const auto end = Clock::now() + std::chrono::seconds(5);
  OrderCommand command{};
  while (!channel.tryReceive(command)) {
    require(Clock::now() < end, timeout);
    sched_yield();
  }
  return command;
}

void waitForChild(pid_t child, bool expectedSuccess) {
  if (!expectedSuccess) {
    kill(child, SIGTERM);
  }
  int status;
  pid_t result;
  do {
    result = waitpid(child, &status, 0);
  } while (result < 0 && errno == EINTR);
  if (expectedSuccess) {
    require(result == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "Gateway exits when control peer disconnects");
  }
}

template <typename Setup, typename Exercise>
void withGateway(const GatewayOptions &options, Setup setup, Exercise exercise,
                 bool privateResponses = false) {
  Fd listener(openOrderListener(0));
  sockaddr_in address{};
  socklen_t size = sizeof(address);
  require(getsockname(listener.get(), reinterpret_cast<sockaddr *>(&address), &size) == 0,
          "Read ephemeral gateway listener address");

  int sockets[2];
  require(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0, "Create control socket pair");
  Fd receiverControl(sockets[0]);
  Fd gatewayControl(sockets[1]);
  const auto child = fork();
  require(child >= 0, "Fork gateway");

  if (child == 0) {
    receiverControl.reset();
    try {
      auto channel = receiveOrderChannel(gatewayControl.get());
      setup();
      const std::vector<ParticipantCredential> credentials{
          {10, testToken(10)}, {20, testToken(20)}, {30, testToken(30)}};
      if (privateResponses) {
        auto responses = receiveOrderResponseChannel(gatewayControl.get());
        runOrderGateway(listener.get(), gatewayControl.get(), channel, credentials, options, &responses);
      } else {
        runOrderGateway(listener.get(), gatewayControl.get(), channel, credentials, options);
      }
    } catch (const std::exception &error) {
      std::cerr << error.what() << '\n';
      _exit(1);
    }
    _exit(0);
  }

  gatewayControl.reset();
  listener.reset();

  try {
    auto receiver = OrderChannel::create();
    exercise(address, receiver, receiverControl.get());
  } catch (...) {
    receiverControl.reset();
    waitForChild(child, false);
    throw;
  }

  receiverControl.reset();
  waitForChild(child, true);
}

void testGateway() {
  withGateway({}, [] {}, [](const sockaddr_in &address, OrderChannel &receiver, int control) {
    setOrderParticipants(receiver, {20, 10});
    for (std::size_t i = 0; i < OrderChannel::capacity; ++i) {
      OrderCommand fixture{};
      fixture.requestId = i + 1;
      require(receiver.trySend(fixture), "Preload the ring for backpressure");
    }
    shareOrderChannel(control, receiver);

    Fd clientA(connectClient(address));
    Fd clientB(connectClient(address));
    Fd invalidClient(connectClient(address));
    Fd spoofingClient(connectClient(address));
    authenticateClient(spoofingClient.get(), 10);
    sendFrame(spoofingClient.get(), order(20, 98));
    requireClosed(spoofingClient.get(), 1000, "Mismatched participant closes the TCP session");
    authenticateClient(clientA.get(), 10);
    authenticateClient(clientB.get(), 20);
    authenticateClient(invalidClient.get(), 30);

    const auto fragmented = order(10, 0x0102030405060708ULL);
    require(fragmented[16] == 1 && fragmented[23] == 8, "Request ID uses network byte order");
    sendAll(clientA.get(), fragmented.data(), 11);
    sendFrame(clientB.get(), order(20, 2));

    for (std::size_t i = 0; i < OrderChannel::capacity; ++i) {
      const auto fixture = receive(receiver);
      require(fixture.ingressSequence == 0 && fixture.requestId == i + 1,
              "Gateway must preserve pending SHM records when the ring is full");
    }

    const auto first = receive(receiver);
    require(first.participantId == 20 && first.requestId == 2 && first.ingressSequence == 1,
            "A complete frame arrives ahead of an incomplete frame on another socket");
    require(first.participantSlot == 0 && first.gatewayReceiveNs != 0,
            "Gateway stamps the partition slot and receive time");
    require(first.action == OrderAction::New && first.kind == OrderKind::Limit &&
                first.side == OrderSide::Buy,
            "Typed limit order supplies its kind and side");

    const auto replacement = order(10, 3, OrderAction::Replace);
    const auto cancellation = order(10, 4, OrderAction::Cancel);
    std::vector<std::uint8_t> batch(fragmented.begin() + 11, fragmented.end());
    batch.insert(batch.end(), replacement.begin(), replacement.end());
    batch.insert(batch.end(), cancellation.begin(), cancellation.end());
    sendAll(clientA.get(), batch.data(), batch.size());

    auto invalid = order(30, 99);
    invalid[0] = 255;
    sendFrame(invalidClient.get(), invalid);

    auto previous = first;
    const std::array requests{0x0102030405060708ULL, 3ULL, 4ULL};
    const std::array actions{OrderAction::New, OrderAction::Replace, OrderAction::Cancel};
    for (std::size_t i = 0; i < requests.size(); ++i) {
      const auto next = receive(receiver);
      require(next.participantId == 10 && next.participantSlot == 1 &&
                  next.requestId == requests[i] && next.action == actions[i],
              "Fragmented and batched TCP orders retain their fields and FIFO order");
      require(next.ingressSequence == previous.ingressSequence + 1 &&
                  next.gatewayReceiveNs >= previous.gatewayReceiveNs,
              "Ingress sequence and receive time advance in observation order");
      require(next.instrumentId == 3 &&
                  next.orderId == (i == 0 ? 0 : 12) &&
                  next.priceTicks == (i == 0 ? 50'000 : i == 1 ? 50'001 : 0) &&
                  next.quantity == (i == 0 ? 10 : i == 1 ? 5 : 0),
              "Wire decoder preserves numeric order fields");
      previous = next;
    }

    sendFrame(clientB.get(), encodeOrderFrame(20, ClientNewMarketOrder{5, 3, OrderSide::Sell, 6}));
    const auto last = receive(receiver);
    require(last.participantId == 20 && last.requestId == 5 &&
                last.ingressSequence == previous.ingressSequence + 1,
            "Invalid client frames leave other TCP sessions available");
    require(last.action == OrderAction::New && last.kind == OrderKind::Market &&
                last.side == OrderSide::Sell && last.instrumentId == 3 &&
                last.quantity == 6 && last.priceTicks == 0 && last.orderId == 0,
            "Typed market order supplies its kind and zeroes unused fields");
  });
}

void testClientLogin() {
  withGateway({}, [] {}, [](const sockaddr_in &address, OrderChannel &receiver, int control) {
    shareOrderChannel(control, receiver);
    const auto port = ntohs(address.sin_port);
    bool rejected = false;
    try {
      OrderClient::login(port, {10, testToken(99)});
    } catch (const std::system_error &error) {
      rejected = error.code() == std::errc::permission_denied;
    }
    require(rejected, "Client login reports rejection before returning a session");

    auto alice = OrderClient::login(port, {10, testToken(10)});
    auto bob = OrderClient::login(port, {20, testToken(20)});

    alice.submit(ClientNewLimitOrder{1, 3, OrderSide::Buy, 50'000, 10});
    alice.replace({2, 3, 12, 50'001, 5});
    alice.cancel({3, 3, 12});
    const auto added = receive(receiver);
    const auto replaced = receive(receiver);
    const auto canceled = receive(receiver);
    require(added.participantId == 10 && added.requestId == 1 &&
                added.action == OrderAction::New && added.kind == OrderKind::Limit,
            "New uses the participant from login");
    require(replaced.participantId == 10 && replaced.requestId == 2 &&
                replaced.action == OrderAction::Replace && replaced.orderId == 12,
            "Replace uses the participant from login");
    require(canceled.participantId == 10 && canceled.requestId == 3 &&
                canceled.action == OrderAction::Cancel && canceled.orderId == 12,
            "Cancel uses the participant from login");

    bob.submit(ClientNewMarketOrder{1, 3, OrderSide::Sell, 6});
    const auto market = receive(receiver);
    require(market.participantId == 20 && market.requestId == 1 &&
                market.action == OrderAction::New && market.kind == OrderKind::Market,
            "Each client session retains its own participant");
  });
}

void testClientReceivesResult() {
  withGateway({}, [] {}, [](const sockaddr_in &address, OrderChannel &receiver, int control) {
    shareOrderChannel(control, receiver);
    auto responses = OrderResponseChannel::create();
    shareOrderResponseChannel(control, responses);
    auto client = OrderClient::login(ntohs(address.sin_port), {10, testToken(10)});
    client.submit(ClientNewLimitOrder{0x0102030405060708ULL, 3, OrderSide::Buy, 50, 6});
    const auto request = receive(receiver);

    OrderResult reply{};
    reply.participantId = request.participantId;
    reply.sessionId = request.sessionId;
    reply.requestId = request.requestId;
    reply.ingressSequence = request.ingressSequence;
    reply.instrumentId = request.instrumentId;
    reply.action = request.action;
    reply.status = ResponseStatus::PartiallyFilled;
    reply.orderId = 88;
    reply.filledQuantity = 4;
    reply.workingQuantity = 2;
    reply.responseNs = 0x0102030405060708ULL;
    const OrderFill fill{17,
                         reply.orderId,
                         0xFEDCBA9876543210ULL,
                         4,
                         reply.ingressSequence,
                         reply.responseNs,
                         reply.participantId,
                         reply.instrumentId,
                         OrderSide::Buy,
                         reply.sessionId};
    require(responses.trySend(OrderEvent(fill)),
            "Publish a fill on shared memory");
    const auto execution = client.receiveEvent();
    require(execution.type == PrivateEventType::Fill, "Expected a TCP fill");
    const auto decoded = execution.asFill();
    require(decoded.tradeId == fill.tradeId &&
                decoded.orderId == fill.orderId &&
                decoded.priceUnits == fill.priceUnits &&
                decoded.quantity == fill.quantity &&
                decoded.eventNs == fill.eventNs && decoded.side == fill.side &&
                decoded.instrumentId == fill.instrumentId &&
                decoded.participantId == 10,
            "C++ client decodes unsigned raw price and private fill fields");
    require(responses.trySend(OrderEvent(reply)),
            "Publish an order response on shared memory");

    const auto event = client.receiveEvent();
    require(event.type == PrivateEventType::Result, "Expected an order result");
    const auto received = event.asResult();
    require(received.participantId == 10 && received.requestId == reply.requestId &&
                received.ingressSequence == reply.ingressSequence && received.instrumentId == 3 &&
                received.action == OrderAction::New && received.status == ResponseStatus::PartiallyFilled &&
                received.rejectReason == RejectReason::None && received.orderId == 88 &&
                received.filledQuantity == 4 && received.workingQuantity == 2 &&
                received.responseNs == reply.responseNs,
            "C++ client decodes its private TCP order result");
  }, true);
}

void testAuthenticationAndTimeouts() {
  GatewayOptions options;
  options.idleTimeout = std::chrono::milliseconds(650);
  options.partialFrameTimeout = std::chrono::milliseconds(160);
  withGateway(options, [] {}, [](const sockaddr_in &address, OrderChannel &receiver, int control) {
    shareOrderChannel(control, receiver);

    Fd unauthenticated(connectClient(address));
    sendFrame(unauthenticated.get(), order(10, 1));
    requireLoginReply(unauthenticated.get(), LoginResponseType::Reject);
    requireClosed(unauthenticated.get(), 1000, "Orders require authentication");

    Fd wrongToken(connectClient(address));
    sendFrame(wrongToken.get(), encodeOrderAuthFrame(10, testToken(99)));
    requireLoginReply(wrongToken.get(), LoginResponseType::Reject);
    requireClosed(wrongToken.get(), 1000, "Unrecognized token must close the session");

    Fd wrongParticipant(connectClient(address));
    authenticateClient(wrongParticipant.get(), 10);
    sendFrame(wrongParticipant.get(), order(20, 2));
    requireClosed(wrongParticipant.get(), 1000, "Authenticated client cannot claim another participant");

    Fd partialAuth(connectClient(address));
    const auto auth = encodeOrderAuthFrame(10, testToken(10));
    sendAll(partialAuth.get(), auth.data(), 8);
    requireClosed(partialAuth.get(), 450, "Incomplete authentication expires");

    Fd idle(connectClient(address));
    authenticateClient(idle.get(), 10);
    sendFrame(idle.get(), order(10, 3));
    const auto first = receive(receiver);
    require(first.participantId == 10 && first.requestId == 3 && first.ingressSequence == 1,
            "Only the authenticated matching participant can submit");
    requireClosed(idle.get(), 1600, "Idle authenticated session expires");

    Fd partial(connectClient(address));
    authenticateClient(partial.get(), 20);
    sendFrame(partial.get(), order(20, 4));
    require(receive(receiver).requestId == 4, "Partial-frame fixture authenticates first");
    const auto incomplete = order(20, 5);
    sendAll(partial.get(), incomplete.data(), 9);
    std::this_thread::sleep_for(std::chrono::milliseconds(85));
    sendAll(partial.get(), incomplete.data() + 9, 1);
    requireClosed(partial.get(), 135, "Later bytes must not renew the partial-frame deadline");

    Fd healthy(connectClient(address));
    authenticateClient(healthy.get(), 30);
    sendFrame(healthy.get(), order(30, 6));
    const auto after = receive(receiver);
    require(after.participantId == 30 && after.requestId == 6 && after.ingressSequence == 3,
            "Gateway keeps serving after authentication failures and timeouts");
  });
}

void testAcceptBackoff() {
  withGateway({}, [] {
    rlimit limit{};
    require(getrlimit(RLIMIT_NOFILE, &limit) == 0, "Read descriptor limit");
    limit.rlim_cur = std::min<rlim_t>(limit.rlim_cur, 48);
    require(setrlimit(RLIMIT_NOFILE, &limit) == 0, "Set test child descriptor limit");

    int last = -1;
    for (;;) {
      const int fd = open("/dev/null", O_RDONLY);
      if (fd < 0) {
        require(errno == EMFILE && last >= 0, "Inject exhaustion into the gateway child");
        break;
      }
      last = fd;
    }
    // The child retains its fixture descriptors for the test. Release one slot
    // for the first TCP client, so one subsequent accept sees EMFILE.
    close(last);
  }, [](const sockaddr_in &address, OrderChannel &receiver, int control) {
    shareOrderChannel(control, receiver);
    Fd established(connectClient(address));
    authenticateClient(established.get(), 10);
    sendFrame(established.get(), order(10, 1));
    require(receive(receiver, "Initial client did not receive an available descriptor").requestId == 1,
            "First client consumes the available descriptor");

    Fd waiting(connectClient(address));
    sendFrame(waiting.get(), encodeOrderAuthFrame(20, testToken(20)));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    sendFrame(established.get(), order(10, 2));
    require(receive(receiver, "Established client stopped working during accept backoff").requestId == 2,
            "Established client works during accept backoff");
    waiting.reset();
    established.reset();

    // The kernel can discard a connection it could not accept. Use a fresh
    // connection to check that the listener resumes after descriptor pressure.
    Fd replacement(connectClient(address));
    authenticateClient(replacement.get(), 20);
    sendFrame(replacement.get(), order(20, 4));
    const auto retried = receive(receiver, "No new connection survived the accept backoff");
    require(retried.participantId == 20 && retried.requestId == 4 &&
                retried.ingressSequence == 3,
            "Gateway resumes accept after a descriptor is released");
  });
}

} // namespace

int main() try {
  testGateway();
  std::cout << "TCP ordering and SHM backpressure passed" << std::endl;
  testClientLogin();
  std::cout << "Client login and session participants passed" << std::endl;
  testClientReceivesResult();
  std::cout << "Private TCP order result passed" << std::endl;
  testAuthenticationAndTimeouts();
  std::cout << "Authentication and both connection deadlines passed" << std::endl;
  testAcceptBackoff();
  std::cout << "FD limit, established client service, and accept recovery passed\n";
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';
  return 1;
}
