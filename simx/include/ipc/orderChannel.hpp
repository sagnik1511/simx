#ifndef SIMX_IPC_ORDER_CHANNEL_HPP
#define SIMX_IPC_ORDER_CHANNEL_HPP

#include "../instrRegistry.hpp"
#include "../participantSlot.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

namespace simx::ipc {

enum class OrderAction : std::uint8_t { New = 1, Cancel = 2, Replace = 3 };
enum class OrderSide : std::uint8_t { Buy = 1, Sell = 2 };
enum class OrderKind : std::uint8_t { Limit = 1, Market = 2 };

struct alignas(64) OrderCommand {
  std::uint64_t requestId{};
  std::uint64_t orderId{};
  std::uint64_t priceTicks{};
  std::uint64_t quantity{};
  std::uint64_t ingressSequence{};
  std::uint64_t gatewayReceiveNs{};
  std::uint32_t participantId{};
  std::uint16_t instrumentId{};
  OrderAction action{};
  OrderSide side{};
  OrderKind kind{};
  std::uint8_t reserved{};
  ParticipantSlot participantSlot{invalidParticipantSlot};
  std::uint32_t sessionId{};
};

static_assert(sizeof(OrderCommand) == 64);
static_assert(std::is_trivially_copyable_v<OrderCommand>);

enum class ResponseStatus : std::uint8_t {
  Accepted = 1, PartiallyFilled, Filled, Cancelled, Rejected
};

enum class RejectReason : std::uint8_t { None, InvalidCommand, UnknownOrder, EngineRejected };

struct alignas(64) OrderResult {
  std::uint64_t requestId{};
  std::uint64_t ingressSequence{};
  std::uint64_t orderId{};
  std::uint64_t filledQuantity{};
  std::uint64_t workingQuantity{};
  std::uint64_t responseNs{};
  std::uint32_t participantId{};
  std::uint16_t instrumentId{};
  OrderAction action{};
  ResponseStatus status{};
  RejectReason rejectReason{};
  std::array<std::uint8_t, 3> reserved{};
  std::uint32_t sessionId{};
};

static_assert(sizeof(OrderResult) == 64);
static_assert(std::is_trivially_copyable_v<OrderResult>);

enum class MarketEventType : std::uint8_t { Trade = 1, Quote = 2 };

struct alignas(64) MarketData {
  std::uint64_t sequence{};
  std::uint64_t eventNs{};
  std::uint64_t price{};
  std::uint64_t quantity{};
  std::uint64_t askPrice{};
  std::uint64_t askQuantity{};
  std::uint16_t instrumentId{};
  MarketEventType type{};
  std::array<std::uint8_t, 13> reserved{};
};

static_assert(sizeof(MarketData) == 64);
static_assert(std::is_trivially_copyable_v<MarketData>);

struct QuoteSnapshot {
  std::uint64_t sequence{};
  std::array<MarketData, INSTRUMENT_REGISTRY_SIZE> quotes{};
};

template <typename Record>
class SharedRing {
  static_assert(std::is_same_v<Record, OrderCommand> || std::is_same_v<Record, OrderResult> ||
                std::is_same_v<Record, MarketData>);

public:
  static constexpr std::size_t capacity = 1024;

  static SharedRing create();

  // Maps an initialized channel. The caller retains ownership of descriptor.
  static SharedRing attach(int descriptor);

  SharedRing(const SharedRing &) = delete;
  SharedRing &operator=(const SharedRing &) = delete;
  SharedRing(SharedRing &&other) noexcept;
  ~SharedRing();

  // Borrowed handle for local descriptor passing.
  int descriptor() const noexcept { return descriptor_; }

  // Use one sender and one receiver per channel. Full and empty return false.
  bool trySend(const Record &record) noexcept;
  bool tryReceive(Record &record) noexcept;

private:
  friend void setOrderParticipants(SharedRing<OrderCommand> &,
                                   const std::vector<std::uint32_t> &);
  friend ParticipantSlot findParticipantSlot(const SharedRing<OrderCommand> &, std::uint32_t) noexcept;
  friend bool commitMarketData(SharedRing<MarketData> &, std::uint64_t, const MarketData *) noexcept;
  friend bool armMarketWake(SharedRing<MarketData> &, std::uint64_t) noexcept;
  friend void disarmMarketWake(SharedRing<MarketData> &) noexcept;
  friend std::uint64_t marketWatermark(const SharedRing<MarketData> &) noexcept;
  friend bool tryReadQuoteSnapshot(const SharedRing<MarketData> &, QuoteSnapshot &) noexcept;

  struct State;
  SharedRing(int descriptor, State *state) noexcept;
  static std::size_t backingSize();
  static SharedRing map(int descriptor);

  int descriptor_;
  State *state_;
};

using OrderChannel = SharedRing<OrderCommand>;
using OrderResponseChannel = SharedRing<OrderResult>;
using MarketDataChannel = SharedRing<MarketData>;

// The worker sets this immutable roster before sharing the order channel.
void setOrderParticipants(OrderChannel &channel, const std::vector<std::uint32_t> &participants);
ParticipantSlot findParticipantSlot(const OrderChannel &channel, std::uint32_t participant) noexcept;

// One publisher commits the attempted feed sequence after writing its events.
// A changed quote is recorded even if there was no room in the live event ring.
// Returns true when the consumer armed a wake-up on its control socket.
bool commitMarketData(MarketDataChannel &channel, std::uint64_t sequence,
                      const MarketData *changedQuote) noexcept;
std::uint64_t marketWatermark(const MarketDataChannel &channel) noexcept;
// One consumer can arm a wake-up before waiting. False means work is ready.
bool armMarketWake(MarketDataChannel &channel, std::uint64_t sequence) noexcept;
void disarmMarketWake(MarketDataChannel &channel) noexcept;
// Returns false if the publisher changes the snapshot during this read.
bool tryReadQuoteSnapshot(const MarketDataChannel &channel, QuoteSnapshot &snapshot) noexcept;

} // namespace simx::ipc

#endif
