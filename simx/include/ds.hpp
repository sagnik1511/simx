#ifndef DS_HPP
#define DS_HPP

#include <array>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <memory_resource>
#include <set>
#include <vector>

constexpr size_t MAX_PRICE_RANGE = 50000;
constexpr std::uint64_t MAX_PRICE = 2 * MAX_PRICE_RANGE;

enum class Side { BUY = 0, SELL = 1 };

enum class OrderType { LIMIT = 0, MARKET = 1 };

struct Order {

  uint64_t orderId;
  Side side;
  OrderType orderType;
  uint64_t price;
  uint64_t quantity;
  uint64_t remQuantity;
  uint64_t ts;

  Order(uint64_t orderId, Side side, OrderType orderType, uint64_t price,
        uint64_t quantity, uint64_t ts)
      : orderId(orderId), side(side), orderType(orderType), price(price),
        quantity(quantity), remQuantity(quantity), ts(ts) {}
};

struct PriceLevel {
  explicit PriceLevel(std::pmr::memory_resource *resource) noexcept : orders(resource) {}

  std::pmr::list<Order *> orders;
};

struct PriceLevelDeleter {
  void operator()(PriceLevel *level) const noexcept {
    auto allocator = std::pmr::polymorphic_allocator<PriceLevel>(
        level->orders.get_allocator().resource());
    level->~PriceLevel();
    allocator.deallocate(level, 1);
  }
};

using PriceLevelPtr = std::unique_ptr<PriceLevel, PriceLevelDeleter>;

struct OrderLocation {
  std::pmr::list<Order *>::iterator position;
  uint16_t instrument;
};

struct Trade {

  uint64_t tradeId;
  uint64_t buyOrderId;
  uint64_t sellOrderId;
  uint64_t price;
  uint64_t quantity;
  uint64_t ts;

  Trade(uint64_t tradeId, uint64_t buyOrderId, uint64_t sellOrderId,
        uint64_t price, uint64_t quantity, uint64_t ts)
      : tradeId(tradeId), buyOrderId(buyOrderId), sellOrderId(sellOrderId),
        price(price), quantity(quantity), ts(ts) {}
};

struct OrderBook {
  OrderBook(std::pmr::memory_resource *resource, std::uint64_t step)
      : tickSize(step), buySide(MAX_PRICE / step + 1), sellSide(buySide.size()),
        buyPrices(resource), sellPrices(resource) {}

  const std::uint64_t tickSize;
  std::vector<PriceLevelPtr> buySide;
  std::vector<PriceLevelPtr> sellSide;

  // Active sets contain compact slot indices, ordered by the underlying price.
  std::pmr::set<uint64_t> buyPrices;
  std::pmr::set<uint64_t> sellPrices;
};

enum class OrderStatus {
  ACCEPTED,
  PARTIALLY_FILLED,
  FILLED,
  CANCELLED,
  MODIFIED,
  REJECTED,
};

struct OrderResponse {
  uint64_t orderId;
  OrderStatus status;
  uint64_t filledQuantity;
  uint64_t remainingQuantity;
  uint64_t ts;

  OrderResponse(uint64_t orderId, OrderStatus status, uint64_t filledQuantity,
                uint64_t remainingQuantity, uint64_t ts)
      : orderId(orderId), status(status), filledQuantity(filledQuantity),
        remainingQuantity(remainingQuantity), ts(ts) {}
};

#endif