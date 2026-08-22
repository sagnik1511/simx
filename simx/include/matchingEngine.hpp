#ifndef ME_HPP
#define ME_HPP

#include "constants.hpp"
#include "ds.hpp"
#include "instrRegistry.hpp"
#include "utils/time.hpp"
#include <iostream>
#include <map>
#include <vector>

using Instrument = uint16_t;

class MatchingEngine {

  const uint64_t startPrice = 50000;

  uint64_t tradeIdCounter = 0;

  // For each symbol, we have an order book
  std::array<OrderBook *, INSTRUMENT_REGISTRY_SIZE> orderBooks{};

  // std::array<Instrument, INSTRUMENT_REGISTRY_SIZE> remOrders;
  std::unordered_map<uint64_t, OrderLocation> orderIdx; // orderId -> price

public:
  const uint64_t priceLevels = MAX_PRICE_RANGE * 2 + 1;
  MatchingEngine() = default;
  ~MatchingEngine() = default;

  void updateBooks(const Instrument &symbol, Order *order);

  std::pair<OrderResponse, Order *> cancel(const Instrument &symbol,
                                           uint64_t orderId);

  std::pair<OrderResponse, std::vector<Trade *>>
  execute(const Instrument &symbol, Order *order);

  std::pair<OrderResponse, std::vector<Trade *>>
  modify(const Instrument &symbol, uint64_t orderId, uint64_t newPrice,
         uint64_t newQuantity);

  void printOrderBook(const Instrument &symbol);
};

#endif