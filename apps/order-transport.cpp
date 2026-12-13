#include "simx/include/ipc/orderGateway.hpp"

#include <charconv>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <optional>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace {

using namespace simx::ipc;

class OpenSocket {
public:
  explicit OpenSocket(int fd) : fd_(fd) {
    if (fd < 0) {
      throw std::system_error(errno, std::generic_category(), "Open socket");
    }
  }
  OpenSocket(const OpenSocket &) = delete;
  ~OpenSocket() { close(fd_); }
  int get() const noexcept { return fd_; }

private:
  int fd_;
};

sockaddr_un controlAddress(const char *path) {
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  const auto size = std::strlen(path);
  if (size == 0 || size >= sizeof(address.sun_path)) {
    throw std::invalid_argument("Invalid Unix socket path");
  }
  std::memcpy(address.sun_path, path, size + 1);
  return address;
}

void receiveOrders(const char *path) {
  OpenSocket listener(socket(AF_UNIX, SOCK_STREAM, 0));
  const auto address = controlAddress(path);
  if (bind(listener.get(), reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0) {
    throw std::system_error(errno, std::generic_category(), "Bind Unix control socket");
  }

  // Remove the path we created when the one-peer demo finishes.
  struct SocketPath {
    const char *value;
    ~SocketPath() { unlink(value); }
  } cleanup{path};
  if (listen(listener.get(), 1) != 0) {
    throw std::system_error(errno, std::generic_category(), "Listen for gateway");
  }
  auto channel = OrderChannel::create();
  std::cout << "Ready on " << path << std::endl;
  OpenSocket peer(accept(listener.get(), nullptr, nullptr));
  shareOrderChannel(peer.get(), channel);

  bool peerClosed = false;
  do {
    OrderCommand order;
    while (channel.tryReceive(order)) {
      std::cout << "seq " << order.ingressSequence << " recv_ns " << order.gatewayReceiveNs
                << " participant " << order.participantId << " request " << order.requestId
                << " action " << static_cast<unsigned>(order.action) << std::endl;
    }
    if (peerClosed) {
      return;
    }

    pollfd event{peer.get(), POLLIN, 0};
    const int ready = poll(&event, 1, 1);
    if (ready < 0 && errno != EINTR) {
      throw std::system_error(errno, std::generic_category(), "Wait for gateway");
    }
    peerClosed = ready > 0;
  } while (true);
}

std::vector<ParticipantCredential> loadCredentials(const char *path) {
  const int descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if (descriptor < 0) {
    throw std::system_error(errno, std::generic_category(), "Open credential file");
  }
  OpenSocket file(descriptor);
  struct stat details {};
  if (fstat(file.get(), &details) != 0) {
    throw std::system_error(errno, std::generic_category(), "Inspect credential file");
  }
  if (!S_ISREG(details.st_mode) || details.st_uid != geteuid() ||
      (details.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
    throw std::invalid_argument("Credentials require an owner-only regular file");
  }

  constexpr std::size_t maxFileBytes = 256 * 1024;
  std::string contents;
  char buffer[4096];
  for (;;) {
    const auto readBytes = read(file.get(), buffer, sizeof(buffer));
    if (readBytes == 0) {
      break;
    }
    if (readBytes < 0) {
      if (errno == EINTR) {
        continue;
      }
      throw std::system_error(errno, std::generic_category(), "Read credential file");
    }
    if (contents.size() + static_cast<std::size_t>(readBytes) > maxFileBytes) {
      throw std::invalid_argument("Credential file exceeds 256 KiB");
    }
    contents.append(buffer, static_cast<std::size_t>(readBytes));
  }

  std::vector<ParticipantCredential> credentials;
  std::istringstream input(contents);
  std::string line;
  while (std::getline(input, line)) {
    std::istringstream fields(line);
    std::string idText, tokenText, extra;
    if (!(fields >> idText) || idText.front() == '#') {
      continue;
    }
    ParticipantCredential credential;
    const auto idEnd = idText.data() + idText.size();
    const auto id = std::from_chars(idText.data(), idEnd, credential.participantId);
    if (id.ec != std::errc{} || id.ptr != idEnd || credential.participantId == 0 ||
        !(fields >> tokenText) || tokenText.size() != 2 * credential.token.size() ||
        fields >> extra) {
      throw std::invalid_argument("Expected a participant ID and a 64-digit hexadecimal token");
    }
    for (std::size_t i = 0; i < credential.token.size(); ++i) {
      unsigned byte;
      const auto first = tokenText.data() + i * 2;
      const auto parsed = std::from_chars(first, first + 2, byte, 16);
      if (parsed.ec != std::errc{} || parsed.ptr != first + 2) {
        throw std::invalid_argument("Invalid hexadecimal credential token");
      }
      credential.token[i] = static_cast<std::uint8_t>(byte);
    }
    credentials.push_back(credential);
  }
  return credentials;
}

void gateway(const char *path, std::string_view portText,
             const char *credentialsPath, const char *responsePath,
             [[maybe_unused]] std::size_t workers = 2) {
  std::uint16_t port = 0;
  const auto parsed = std::from_chars(portText.data(), portText.data() + portText.size(), port);
  if (parsed.ec != std::errc{} || parsed.ptr != portText.data() + portText.size() || port == 0) {
    throw std::invalid_argument("Expected a TCP port in the range 1..65535");
  }

  const auto credentials = loadCredentials(credentialsPath);
  if (credentials.empty()) {
    throw std::invalid_argument("Credential file contains no participants");
  }

  std::optional<OpenSocket> responsePeer;
  std::optional<OrderResponseChannel> responses;
  if (responsePath != nullptr) {
    responsePeer.emplace(socket(AF_UNIX, SOCK_STREAM, 0));
    const auto responseAddress = controlAddress(responsePath);
    if (connect(responsePeer->get(), reinterpret_cast<const sockaddr *>(&responseAddress),
                sizeof(responseAddress)) != 0) {
      throw std::system_error(errno, std::generic_category(), "Connect to SHM response publisher");
    }
    responses.emplace(receiveOrderResponseChannel(responsePeer->get()));
  }
  OpenSocket peer(socket(AF_UNIX, SOCK_STREAM, 0));
  const auto address = controlAddress(path);
  if (connect(peer.get(), reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0) {
    throw std::system_error(errno, std::generic_category(), "Connect to SHM receiver");
  }
  auto channel = receiveOrderChannel(peer.get());
  OpenSocket listener(openOrderListener(port));
  std::cout << "Listening on 127.0.0.1:" << port << std::endl;
#ifdef SIMX_SHARDED_ORDER_GATEWAY
  runShardedOrderGateway(listener.get(), peer.get(), channel, credentials,
                         *responses, responsePeer->get(), workers);
#else
  runOrderGateway(listener.get(), peer.get(), channel, credentials, {},
                  responses ? &*responses : nullptr, responsePeer ? responsePeer->get() : -1);
#endif
}

} // namespace

int main(int argc, char **argv) try {
  if (argc == 3 && std::string_view(argv[1]) == "receive") {
    receiveOrders(argv[2]);
#ifdef SIMX_SHARDED_ORDER_GATEWAY
  } else if ((argc == 6 || argc == 7) &&
             std::string_view(argv[1]) == "gateway") {
    std::size_t workers = 2;
    if (argc == 7) {
      const std::string_view value(argv[6]);
      const auto parsed =
          std::from_chars(value.data(), value.data() + value.size(), workers);
      if (parsed.ec != std::errc{} ||
          parsed.ptr != value.data() + value.size() ||
          (workers != 2 && workers != 3)) {
        throw std::invalid_argument("Expected two or three gateway workers");
      }
    }
    gateway(argv[2], argv[3], argv[4], argv[5], workers);
#else
  } else if ((argc == 5 || argc == 6) && std::string_view(argv[1]) == "gateway") {
    gateway(argv[2], argv[3], argv[4], argc == 6 ? argv[5] : nullptr);
#endif
  } else {
    std::cerr << "Usage: " << argv[0] << " receive CONTROL_SOCKET\n"
#ifdef SIMX_SHARDED_ORDER_GATEWAY
              << "       " << argv[0]
              << " gateway CONTROL_SOCKET TCP_PORT CREDENTIALS_FILE "
                 "RESPONSE_SOCKET [WORKERS]\n";
#else
              << "       " << argv[0] << " gateway CONTROL_SOCKET TCP_PORT CREDENTIALS_FILE [RESPONSE_SOCKET]\n";
#endif
    return 1;
  }
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';
  return 1;
}
