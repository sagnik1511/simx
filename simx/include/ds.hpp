#ifndef DS_HPP
#define DS_HPP

#include <array>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <set>

constexpr size_t MAX_PRICE_RANGE = 50000;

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

  std::list<Order *> orders;
};

struct OrderLocation {
  std::list<Order *>::iterator position;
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

  std::array<std::unique_ptr<PriceLevel>, MAX_PRICE_RANGE * 2 + 1> buySide{};
  std::array<std::unique_ptr<PriceLevel>, MAX_PRICE_RANGE * 2 + 1> sellSide{};

  std::set<uint64_t> buyPrices;
  std::set<uint64_t> sellPrices;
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