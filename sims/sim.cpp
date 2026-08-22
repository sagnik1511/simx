#include "simx/simx.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <random>
#include <vector>

using InstrumentId = uint16_t;

// ============================================================
// Statistics
// ============================================================

struct MarketStats {

  uint64_t events = 0;

  uint64_t orders = 0;
  uint64_t limitOrders = 0;
  uint64_t marketOrders = 0;

  uint64_t cancels = 0;
  uint64_t modifies = 0;

  uint64_t trades = 0;
  uint64_t tradedQuantity = 0;

  uint64_t filled = 0;
  uint64_t partialFilled = 0;
  uint64_t cancelled = 0;

  uint64_t resting = 0;
};

// ============================================================
// Benchmark Result
// ============================================================

struct BenchmarkResult {

  uint64_t minLatencyNs;
  uint64_t p50Ns;
  uint64_t p90Ns;
  uint64_t p95Ns;
  uint64_t p99Ns;
  uint64_t p999Ns;
  uint64_t maxLatencyNs;

  double averageLatencyNs;
  double totalSeconds;
  double eventsPerSecond;
};

// ============================================================
// Resting Order Tracker
// ============================================================
//
// Keeps the simulator's view of resting orders synchronized
// with the matching engine.
//
// ids:
//     Used for random order selection.
//
// index:
//     orderId -> index in ids
//     Allows O(1) removal.
//
// orders:
//     orderId -> Order*
//     Allows O(1) access to the actual order.
//
// ============================================================

struct RestingOrderTracker {

  std::vector<uint64_t> ids;

  std::unordered_map<uint64_t, size_t> index;

  std::unordered_map<uint64_t, Order *> orders;

  void reserve(size_t n) {

    ids.reserve(n);
    index.reserve(n);
    orders.reserve(n);
  }

  bool empty() const { return ids.empty(); }

  size_t size() const { return ids.size(); }

  uint64_t randomId(std::mt19937_64 &rng) const {

    std::uniform_int_distribution<size_t> dist(0, ids.size() - 1);

    return ids[dist(rng)];
  }

  void add(Order *order) {

    uint64_t orderId = order->orderId;

    index[orderId] = ids.size();

    ids.push_back(orderId);

    orders[orderId] = order;
  }

  Order *get(uint64_t orderId) {

    auto it = orders.find(orderId);

    if (it == orders.end())
      return nullptr;

    return it->second;
  }

  Order *remove(uint64_t orderId) {

    auto orderIt = orders.find(orderId);

    if (orderIt == orders.end())
      return nullptr;

    Order *order = orderIt->second;

    size_t removeIndex = index[orderId];

    uint64_t lastId = ids.back();

    /*
     * Move last element into removed position.
     */

    ids[removeIndex] = lastId;

    index[lastId] = removeIndex;

    ids.pop_back();

    index.erase(orderId);

    orders.erase(orderId);

    return order;
  }
};

// ============================================================
// Process Trades
// ============================================================
//
// Trades returned by the engine can remove resting orders
// that were sitting in the book.
//
// This keeps the simulator's resting-order tracker in sync
// with the actual matching engine.
//
// ============================================================

static void processTrades(std::vector<Trade *> &trades, MarketStats &stats,
                          RestingOrderTracker &restingOrders) {

  for (Trade *trade : trades) {

    if (trade == nullptr)
      continue;

    stats.trades++;

    stats.tradedQuantity += trade->quantity;

    /*
     * --------------------------------------------------------
     * BUY ORDER
     * --------------------------------------------------------
     */

    Order *buyOrder = restingOrders.get(trade->buyOrderId);

    if (buyOrder != nullptr && buyOrder->remQuantity == 0) {

      restingOrders.remove(trade->buyOrderId);

      delete buyOrder;
    }

    /*
     * --------------------------------------------------------
     * SELL ORDER
     * --------------------------------------------------------
     */

    Order *sellOrder = restingOrders.get(trade->sellOrderId);

    if (sellOrder != nullptr && sellOrder->remQuantity == 0) {

      restingOrders.remove(trade->sellOrderId);

      delete sellOrder;
    }

    delete trade;
  }

  trades.clear();
}

// ============================================================
// Percentile
// ============================================================

static uint64_t percentile(const std::vector<uint64_t> &sortedLatencies,
                           double p) {

  const size_t n = sortedLatencies.size();

  size_t index = static_cast<size_t>(p * static_cast<double>(n - 1));

  return sortedLatencies[index];
}

// ============================================================
// Calculate Results
// ============================================================

static BenchmarkResult calculateResults(std::vector<uint64_t> &latencies,
                                        uint64_t totalNanoseconds) {

  std::sort(latencies.begin(), latencies.end());

  const size_t n = latencies.size();

  double totalSeconds = static_cast<double>(totalNanoseconds) / 1'000'000'000.0;

  double averageLatencyNs = 0.0;

  for (uint64_t latency : latencies) {

    averageLatencyNs += static_cast<double>(latency);
  }

  averageLatencyNs /= static_cast<double>(n);

  double eventsPerSecond = static_cast<double>(n) / totalSeconds;

  return {

      latencies.front(),

      percentile(latencies, 0.50),

      percentile(latencies, 0.90),

      percentile(latencies, 0.95),

      percentile(latencies, 0.99),

      percentile(latencies, 0.999),

      latencies.back(),

      averageLatencyNs,

      totalSeconds,

      eventsPerSecond};
}

// ============================================================
// Print Latency Results
// ============================================================

static void printLatencyResults(const BenchmarkResult &result) {

  std::cout << "\n";

  std::cout << "----------------------------------------\n";

  std::cout << "Latency\n";

  std::cout << "----------------------------------------\n";

  std::cout << std::fixed << std::setprecision(3);

  std::cout << "Min latency   : " << result.minLatencyNs << " ns\n";

  std::cout << "Average       : " << result.averageLatencyNs << " ns\n";

  std::cout << "P50 latency   : " << result.p50Ns << " ns\n";

  std::cout << "P90 latency   : " << result.p90Ns << " ns\n";

  std::cout << "P95 latency   : " << result.p95Ns << " ns\n";

  std::cout << "P99 latency   : " << result.p99Ns << " ns\n";

  std::cout << "P99.9 latency : " << result.p999Ns << " ns\n";

  std::cout << "Max latency   : " << result.maxLatencyNs << " ns\n";

  std::cout << "\n";

  std::cout << "Total time    : " << result.totalSeconds << " sec\n";

  std::cout << "Events/sec    : " << result.eventsPerSecond << "\n";
}

// ============================================================
// Main
// ============================================================

int main() {

  // ==========================================================
  // Configuration
  // ==========================================================

  constexpr uint64_t NUM_EVENTS = 10'000'000;

  constexpr uint64_t SNAPSHOT_INTERVAL = 500'000;

  /*
   * Instrument 0 corresponds to:
   *
   * INSTRUMENT_REGISTRY[0]
   *
   * For your current registry this is ALPHA.
   */

  constexpr InstrumentId instrumentId = 0;

  // ==========================================================
  // Engine
  // ==========================================================

  MatchingEngine engine;

  MarketStats stats;

  // ==========================================================
  // Latency storage
  // ==========================================================

  std::vector<uint64_t> latencies;

  latencies.reserve(NUM_EVENTS);

  // ==========================================================
  // Random generator
  // ==========================================================

  std::mt19937_64 rng(42);

  uint64_t midPrice = 100;

  uint64_t nextOrderId = 1;

  // ==========================================================
  // Resting order tracking
  // ==========================================================

  RestingOrderTracker restingOrders;

  restingOrders.reserve(NUM_EVENTS);

  // ==========================================================
  // Random distributions
  // ==========================================================

  std::uniform_int_distribution<int> eventDist(0, 99);

  std::uniform_int_distribution<int> quantityDist(1, 100);

  std::uniform_int_distribution<int> priceOffsetDist(1, 5);

  // ==========================================================
  // Snapshot helper
  // ==========================================================

  auto printSnapshot = [&](uint64_t event) {
    if (SNAPSHOT_INTERVAL == 0)
      return;

    if ((event + 1) % SNAPSHOT_INTERVAL != 0)
      return;

    std::cout << "\n";

    std::cout << "========================================\n";

    std::cout << "ORDER BOOK SNAPSHOT @ " << (event + 1) << " EVENTS\n";

    std::cout << "========================================\n";

    std::cout << "Instrument ID : " << instrumentId << "\n";

    std::cout << "Instrument    : " << INSTRUMENT_REGISTRY[instrumentId]
              << "\n";

    std::cout << "Resting orders : " << restingOrders.size() << "\n";

    engine.printOrderBook(instrumentId);
  };

  // ==========================================================
  // Start simulation
  // ==========================================================

  auto totalStart = std::chrono::steady_clock::now();

  // ==========================================================
  // Market simulation
  // ==========================================================

  for (uint64_t event = 0; event < NUM_EVENTS; ++event) {

    int eventType = eventDist(rng);

    // ========================================================
    // CANCEL
    // ========================================================

    if (eventType < 10 && !restingOrders.empty()) {

      uint64_t orderId = restingOrders.randomId(rng);

      auto start = std::chrono::steady_clock::now();

      auto [response, order] = engine.cancel(instrumentId, orderId);

      auto end = std::chrono::steady_clock::now();

      uint64_t latency =
          std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
              .count();

      latencies.push_back(latency);

      stats.events++;

      stats.cancels++;

      if (response.status == OrderStatus::CANCELLED) {

        stats.cancelled++;

        /*
         * Remove from simulator.
         */

        restingOrders.remove(orderId);

        /*
         * cancel() returns ownership
         * of the removed order.
         */

        delete order;
      }

      printSnapshot(event);

      continue;
    }

    // ========================================================
    // MODIFY
    // ========================================================

    if (eventType < 20 && !restingOrders.empty()) {

      uint64_t orderId = restingOrders.randomId(rng);

      uint64_t newPrice;

      if (eventDist(rng) < 50) {

        newPrice = midPrice - priceOffsetDist(rng);

      } else {

        newPrice = midPrice + priceOffsetDist(rng);
      }

      auto start = std::chrono::steady_clock::now();

      auto [response, trades] =
          engine.modify(instrumentId, orderId, newPrice, 1);

      auto end = std::chrono::steady_clock::now();

      uint64_t latency =
          std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
              .count();

      latencies.push_back(latency);

      stats.events++;

      stats.modifies++;

      /*
       * Modified order may execute
       * against another resting order.
       */

      processTrades(trades, stats, restingOrders);

      if (response.status == OrderStatus::FILLED) {

        stats.filled++;

        /*
         * The modified order is
         * no longer resting.
         */

        Order *order = restingOrders.remove(orderId);

        if (order != nullptr)
          delete order;
      }

      printSnapshot(event);

      continue;
    }

    // ========================================================
    // MARKET ORDER
    // ========================================================

    if (eventType < 35) {

      Side side = (eventDist(rng) < 50) ? Side::BUY : Side::SELL;

      uint64_t quantity = quantityDist(rng);

      Order *order =
          new Order(nextOrderId++, side, OrderType::MARKET, 0, quantity, event);

      auto start = std::chrono::steady_clock::now();

      auto [response, trades] = engine.execute(instrumentId, order);

      auto end = std::chrono::steady_clock::now();

      uint64_t latency =
          std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
              .count();

      latencies.push_back(latency);

      stats.events++;

      stats.orders++;

      stats.marketOrders++;

      /*
       * Market order can consume
       * multiple resting orders.
       */

      processTrades(trades, stats, restingOrders);

      if (response.status == OrderStatus::FILLED) {

        stats.filled++;

      } else if (response.status == OrderStatus::PARTIALLY_FILLED) {

        stats.partialFilled++;

      } else if (response.status == OrderStatus::CANCELLED) {

        stats.cancelled++;
      }

      /*
       * Market orders never rest.
       */

      delete order;

      printSnapshot(event);

      continue;
    }

    // ========================================================
    // LIMIT ORDER
    // ========================================================

    Side side = (eventDist(rng) < 50) ? Side::BUY : Side::SELL;

    uint64_t quantity = quantityDist(rng);

    uint64_t offset = priceOffsetDist(rng);

    uint64_t price;

    if (side == Side::BUY) {

      price = midPrice - offset;

    } else {

      price = midPrice + offset;
    }

    Order *order = new Order(nextOrderId++, side, OrderType::LIMIT, price,
                             quantity, event);

    auto start = std::chrono::steady_clock::now();

    auto [response, trades] = engine.execute(instrumentId, order);

    auto end = std::chrono::steady_clock::now();

    uint64_t latency =
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
            .count();

    latencies.push_back(latency);

    stats.events++;

    stats.orders++;

    stats.limitOrders++;

    /*
     * Incoming limit order can consume
     * existing resting orders.
     */

    processTrades(trades, stats, restingOrders);

    // --------------------------------------------------------
    // Fully filled
    // --------------------------------------------------------

    if (response.status == OrderStatus::FILLED) {

      stats.filled++;

      /*
       * Incoming order never rested.
       */

      delete order;

      printSnapshot(event);

      continue;
    }

    // --------------------------------------------------------
    // Partially filled
    // --------------------------------------------------------

    if (response.status == OrderStatus::PARTIALLY_FILLED) {

      stats.partialFilled++;

      stats.resting++;

      /*
       * Engine still contains the Order*.
       */

      restingOrders.add(order);

      printSnapshot(event);

      continue;
    }

    // --------------------------------------------------------
    // Accepted / resting
    // --------------------------------------------------------

    if (response.status == OrderStatus::ACCEPTED) {

      stats.resting++;

      /*
       * Engine now owns the active
       * order-book reference.
       */

      restingOrders.add(order);

      printSnapshot(event);

      continue;
    }

    /*
     * Anything else isn't resting.
     */

    delete order;

    printSnapshot(event);
  }

  // ==========================================================
  // End simulation
  // ==========================================================

  auto totalEnd = std::chrono::steady_clock::now();

  uint64_t totalNanoseconds =
      std::chrono::duration_cast<std::chrono::nanoseconds>(totalEnd -
                                                           totalStart)
          .count();

  double totalSeconds = static_cast<double>(totalNanoseconds) / 1'000'000'000.0;

  double eventsPerSecond = static_cast<double>(NUM_EVENTS) / totalSeconds;

  // ==========================================================
  // Calculate benchmark
  // ==========================================================

  BenchmarkResult result = calculateResults(latencies, totalNanoseconds);

  // ==========================================================
  // Results
  // ==========================================================

  std::cout << "\n";

  std::cout << "========================================\n";

  std::cout << "       SIMX MARKET SIMULATION           \n";

  std::cout << "========================================\n";

  std::cout << "Events              : " << NUM_EVENTS << "\n";

  std::cout << "Instrument ID       : " << instrumentId << "\n";

  std::cout << "Instrument           : " << INSTRUMENT_REGISTRY[instrumentId]
            << "\n";

  std::cout << "Simulation time     : " << totalSeconds << " sec\n";

  std::cout << "Simulation throughput : " << eventsPerSecond << " events/sec\n";

  printLatencyResults(result);

  // ==========================================================
  // Market statistics
  // ==========================================================

  std::cout << "\n";

  std::cout << "----------------------------------------\n";

  std::cout << "Market Statistics\n";

  std::cout << "----------------------------------------\n";

  std::cout << "Orders              : " << stats.orders << "\n";

  std::cout << "Limit orders        : " << stats.limitOrders << "\n";

  std::cout << "Market orders       : " << stats.marketOrders << "\n";

  std::cout << "Cancels             : " << stats.cancels << "\n";

  std::cout << "Modifies            : " << stats.modifies << "\n";

  std::cout << "\n";

  std::cout << "Trades              : " << stats.trades << "\n";

  std::cout << "Traded quantity     : " << stats.tradedQuantity << "\n";

  std::cout << "Filled orders       : " << stats.filled << "\n";

  std::cout << "Partial fills       : " << stats.partialFilled << "\n";

  std::cout << "Cancelled orders    : " << stats.cancelled << "\n";

  std::cout << "Resting orders      : " << restingOrders.size() << "\n";

  std::cout << "========================================\n";

  // ==========================================================
  // Final order book
  // ==========================================================

  engine.printOrderBook(instrumentId);

  return 0;
}