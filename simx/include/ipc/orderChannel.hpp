#ifndef SIMX_IPC_ORDER_CHANNEL_HPP
#define SIMX_IPC_ORDER_CHANNEL_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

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
  std::array<std::uint8_t, 7> reserved{};
};

static_assert(sizeof(OrderCommand) == 64);
static_assert(std::is_trivially_copyable_v<OrderCommand>);

class OrderChannel {
public:
  static constexpr std::size_t capacity = 1024;

  static OrderChannel create();

  // Maps an initialized channel. The caller retains ownership of descriptor.
  static OrderChannel attach(int descriptor);

  OrderChannel(const OrderChannel &) = delete;
  OrderChannel &operator=(const OrderChannel &) = delete;
  OrderChannel(OrderChannel &&other) noexcept;
  ~OrderChannel();

  // Borrowed handle for local descriptor passing.
  int descriptor() const noexcept { return descriptor_; }

  // Use one sender and one receiver per channel. Full and empty return false.
  bool trySend(const OrderCommand &command) noexcept;
  bool tryReceive(OrderCommand &command) noexcept;

private:
  struct State;
  OrderChannel(int descriptor, State *state) noexcept;
  static std::size_t backingSize();
  static OrderChannel map(int descriptor);

  int descriptor_;
  State *state_;
};

} // namespace simx::ipc

#endif
