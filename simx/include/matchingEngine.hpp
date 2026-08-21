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

  uint64_t startPrice = 0;

  uint64_t tradeIdCounter = 0;
  // For each symbol, we have an order book
  std::map<std::string, OrderBook *> orderBooks;

  std::map<std::string, uint64_t> remOrders; // symbol -> remaining orders count
  std::map<uint64_t, Order *> orderIdx;      // orderId -> price

public:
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