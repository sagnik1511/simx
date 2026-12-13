#ifndef SIMX_IPC_ORDER_GATEWAY_HPP
#define SIMX_IPC_ORDER_GATEWAY_HPP

#include "orderChannel.hpp"

#include <chrono>
#include <vector>

namespace simx::ipc {

using OrderFrame = std::array<std::uint8_t, 48>;
constexpr std::size_t orderFillFrameSize = 52;
using OrderResultFrame = std::array<std::uint8_t, 54>;
using OrderToken = std::array<std::uint8_t, 32>;

// Client requests contain only the values needed to describe the operation.
struct ClientNewLimitOrder {
  std::uint64_t requestId{};
  std::uint16_t instrumentId{};
  OrderSide side{};
  std::uint64_t priceTicks{};
  std::uint64_t quantity{};
};

struct ClientNewMarketOrder {
  std::uint64_t requestId{};
  std::uint16_t instrumentId{};
  OrderSide side{};
  std::uint64_t quantity{};
};

struct ClientCancelOrder {
  std::uint64_t requestId{};
  std::uint16_t instrumentId{};
  std::uint64_t orderId{};
};

struct ClientReplaceOrder {
  std::uint64_t requestId{};
  std::uint16_t instrumentId{};
  std::uint64_t orderId{};
  std::uint64_t priceTicks{};
  std::uint64_t quantity{};
};

struct ParticipantCredential {
  std::uint32_t participantId{};
  OrderToken token{};
};

// Each login response consists of one type byte and has no payload.
enum class LoginResponseType : std::uint8_t { Ack = 1, Reject = 2 };
constexpr auto orderResultType =
    static_cast<std::uint8_t>(PrivateEventType::Result);
constexpr auto orderFillType =
    static_cast<std::uint8_t>(PrivateEventType::Fill);

// One blocking IPv4 loopback connection, owned and used by one caller.
class OrderClient {
public:
  // Returns a session only after the gateway acknowledges the login.
  static OrderClient login(std::uint16_t port, const ParticipantCredential &credential);

  OrderClient(const OrderClient &) = delete;
  OrderClient &operator=(const OrderClient &) = delete;
  OrderClient(OrderClient &&other) noexcept;
  ~OrderClient();

  void submit(const ClientNewLimitOrder &order);
  void submit(const ClientNewMarketOrder &order);
  void cancel(const ClientCancelOrder &order);
  void replace(const ClientReplaceOrder &order);
  OrderEvent receiveEvent();

private:
  OrderClient(int socket, std::uint32_t participantId) noexcept;
  void sendFrame(const OrderFrame &frame);

  int socket_;
  std::uint32_t participantId_;
  std::array<std::uint8_t, 4096> replies_{};
  std::size_t replyBegin_ = 0;
  std::size_t replyEnd_ = 0;
};

struct GatewayOptions {
  std::size_t maxClients = 256;
  std::chrono::milliseconds idleTimeout{60'000};
  std::chrono::milliseconds partialFrameTimeout{5'000};
  std::chrono::milliseconds acceptBackoff{100};
};

// A connection begins with this frame before submitting orders.
OrderFrame encodeOrderAuthFrame(std::uint32_t participantId, const OrderToken &token) noexcept;

// Encode a client request with the participant ID used to authenticate the connection.
OrderFrame encodeOrderFrame(std::uint32_t participantId, const ClientNewLimitOrder &order) noexcept;
OrderFrame encodeOrderFrame(std::uint32_t participantId, const ClientNewMarketOrder &order) noexcept;
OrderFrame encodeOrderFrame(std::uint32_t participantId, const ClientCancelOrder &order) noexcept;
OrderFrame encodeOrderFrame(std::uint32_t participantId, const ClientReplaceOrder &order) noexcept;

// TCP uses a fixed-width, big-endian frame independent of the SHM ABI.
OrderFrame encodeOrderFrame(const OrderCommand &command) noexcept;
bool decodeOrderFrame(const OrderFrame &frame, OrderCommand &command) noexcept;

// Exchange a descriptor over the gateway's dedicated Unix control connection.
void shareOrderChannel(int control, const OrderChannel &channel);
OrderChannel receiveOrderChannel(int control);
void shareOrderResponseChannel(int control, const OrderResponseChannel &channel);
OrderResponseChannel receiveOrderResponseChannel(int control);
void shareMarketDataChannel(int control, const MarketDataChannel &channel);
MarketDataChannel receiveMarketDataChannel(int control);

// Returns an owned IPv4 loopback listener. Port zero selects a free port.
int openOrderListener(std::uint16_t port);

// Owns TCP clients and writes one SHM ring until the control peer disconnects.
// The listener and control descriptors remain caller-owned.
void runOrderGateway(int listener, int control, OrderChannel &channel,
                     const std::vector<ParticipantCredential> &credentials,
                     const GatewayOptions &options = {},
                     OrderResponseChannel *responses = nullptr, int responseControl = -1);

#ifdef SIMX_SHARDED_ORDER_GATEWAY
void runShardedOrderGateway(int listener, int control, OrderChannel &orders,
                            const std::vector<ParticipantCredential> &credentials,
                            OrderResponseChannel &responses, int responseControl);
#endif

} // namespace simx::ipc

#endif
