#ifndef ME_HPP
#define ME_HPP

#include "constants.hpp"
#include "ds.hpp"
#include "utils/time.hpp"
#include <iostream>
#include <map>
#include <string>
#include <vector>

class MatchingEngine {

  const uint64_t startPrice = 100;

  uint64_t tradeIdCounter = 0;
  // For each symbol, we have an order book
  std::map<std::string, OrderBook *> orderBooks;

  std::map<std::string, uint64_t> remOrders; // symbol -> remaining orders count
  std::map<uint64_t, OrderLocation> orderIdx; // orderId -> price

public:
  const uint64_t priceLevels = MAX_PRICE_RANGE * 2 + 1;
  MatchingEngine() = default;
  ~MatchingEngine() = default;

  void updateBooks(const std::string &symbol, Order *order);

  std::pair<OrderResponse, Order *> cancel(const std::string &symbol,
                                           uint64_t orderId);

  std::pair<OrderResponse, std::vector<Trade *>>
  execute(const std::string &symbol, Order *order);

  std::pair<OrderResponse, std::vector<Trade *>>
  modify(const std::string &symbol, uint64_t orderId, uint64_t newPrice,
         uint64_t newQuantity);

  void printOrderBook(const std::string &symbol);
};

#endif