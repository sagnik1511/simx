#ifndef ME_HPP
#define ME_HPP

#include "constants.hpp"
#include "ds.hpp"
#include "instrRegistry.hpp"
#include "utils/time.hpp"
#include <filesystem>
#include <iostream>
#include <memory>
#include <memory_resource>
#include <optional>
#include <unordered_map>
#include <vector>

using Instrument = uint16_t;

struct BestPrices {
  std::optional<std::uint64_t> bid;
  std::optional<std::uint64_t> ask;
};

class MatchingEngine {

  const uint64_t startPrice = 50000;

  uint64_t tradeIdCounter = 0;
  std::array<uint64_t, INSTRUMENT_REGISTRY_SIZE> lastTradedPrices{};

  // Keep the resource alive until the books and index have been destroyed.
  // Large allocations, such as index bucket arrays, go directly to the upstream allocator.
  std::pmr::unsynchronized_pool_resource bookNodes{std::pmr::pool_options{0, 256}};

  // For each symbol, we have an order book
  std::array<std::unique_ptr<OrderBook>, INSTRUMENT_REGISTRY_SIZE> orderBooks{};

  std::pmr::unordered_map<uint64_t, OrderLocation> orderIdx{&bookNodes};

  bool validPrice(uint64_t price) const {
    return price >= startPrice - MAX_PRICE_RANGE &&
           price <= startPrice + MAX_PRICE_RANGE;
  }

  OrderBook &ensureBook(Instrument symbol);
  Order *removeOrder(const Instrument &symbol, uint64_t orderId);

public:
  const uint64_t priceLevels = MAX_PRICE_RANGE * 2 + 1;
  MatchingEngine() = default;
  explicit MatchingEngine(const std::filesystem::path &ltpDirectory);
  ~MatchingEngine() = default;

  // Run before trading. expectedLiveOrders is the total across active books.
  void warmUp(const std::vector<Instrument> &activeInstruments,
              size_t expectedLiveOrders);

  size_t liveOrderIndexBucketCount() const noexcept {
    return orderIdx.bucket_count();
  }

  uint64_t lastTradedPrice(Instrument symbol) const {
    return lastTradedPrices.at(symbol);
  }

  // Call once trading has stopped and the final order has been processed.
  std::filesystem::path saveClosingPrices(const std::filesystem::path &ltpDirectory,
                                         const std::string &tradingDate) const;

  BestPrices bestPrices(Instrument symbol) const;

  void updateBooks(const Instrument &symbol, Order *order);

  std::pair<OrderResponse, Order *> cancel(const Instrument &symbol,
                                           uint64_t orderId);

  // Commands replace the caller's trade results and retain the buffer's capacity.
  OrderResponse execute(const Instrument &symbol, Order *order,
                        std::vector<Trade> &executedTrades);

  OrderResponse modify(const Instrument &symbol, uint64_t orderId, uint64_t newPrice,
                       uint64_t newQuantity, std::vector<Trade> &executedTrades);

  void printOrderBook(const Instrument &symbol);
};

#endif