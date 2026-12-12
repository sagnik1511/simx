#ifndef ME_HPP
#define ME_HPP

#include "constants.hpp"
#include "ds.hpp"
#include "instrRegistry.hpp"
#include "utils/time.hpp"
#include <filesystem>
#include <iostream>
#include <map>
#include <vector>

using Instrument = uint16_t;

class MatchingEngine {

  const uint64_t startPrice = 50000;

  uint64_t tradeIdCounter = 0;
  std::array<uint64_t, INSTRUMENT_REGISTRY_SIZE> lastTradedPrices{};

  // For each symbol, we have an order book
  std::array<OrderBook *, INSTRUMENT_REGISTRY_SIZE> orderBooks{};

  // std::array<Instrument, INSTRUMENT_REGISTRY_SIZE> remOrders;
  std::unordered_map<uint64_t, OrderLocation> orderIdx; // orderId -> price

  bool validPrice(uint64_t price) const {
    return price >= startPrice - MAX_PRICE_RANGE &&
           price <= startPrice + MAX_PRICE_RANGE;
  }

  Order *removeOrder(const Instrument &symbol, uint64_t orderId);

public:
  const uint64_t priceLevels = MAX_PRICE_RANGE * 2 + 1;
  MatchingEngine() = default;
  explicit MatchingEngine(const std::filesystem::path &ltpDirectory);
  ~MatchingEngine() = default;

  uint64_t lastTradedPrice(Instrument symbol) const {
    return lastTradedPrices.at(symbol);
  }

  // Call once trading has stopped and the final order has been processed.
  std::filesystem::path saveClosingPrices(const std::filesystem::path &ltpDirectory,
                                         const std::string &tradingDate) const;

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