#include "simx/simx.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <random>
#include <string>
#include <vector>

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
// Trade cleanup
// ============================================================

static void cleanupTrades(std::vector<Trade *> &trades, MarketStats &stats) {

  for (Trade *trade : trades) {

    if (trade != nullptr) {
      stats.trades++;
      stats.tradedQuantity += trade->quantity;

      delete trade;
    }
  }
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
// Calculate benchmark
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

  return {latencies.front(),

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
// Print latency results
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

  // ----------------------------------------------------------
  // Configuration
  // ----------------------------------------------------------

  constexpr uint64_t NUM_EVENTS = 1'000'000;

  const std::string symbol = "AAPL";

  MatchingEngine engine;

  MarketStats stats;

  /*
   * One latency value per event.
   *
   * 1,000,000 × 8 bytes ≈ 8 MB.
   */

  std::vector<uint64_t> latencies;

  latencies.reserve(NUM_EVENTS);

  // ----------------------------------------------------------
  // Random engine
  // ----------------------------------------------------------

  std::mt19937_64 rng(42);

  uint64_t midPrice = 100;

  uint64_t nextOrderId = 1;

  // ----------------------------------------------------------
  // Resting order tracking
  // ----------------------------------------------------------

  std::vector<uint64_t> restingOrders;

  restingOrders.reserve(NUM_EVENTS);

  // ----------------------------------------------------------
  // Random distributions
  // ----------------------------------------------------------

  std::uniform_int_distribution<int> eventDist(0, 99);

  std::uniform_int_distribution<int> quantityDist(1, 100);

  std::uniform_int_distribution<int> priceOffsetDist(1, 5);

  // ==========================================================
  // START COMPLETE SIMULATION
  // ==========================================================

  auto totalStart = std::chrono::steady_clock::now();

  // ==========================================================
  // MARKET SIMULATION
  // ==========================================================

  for (uint64_t event = 0; event < NUM_EVENTS; ++event) {

    int eventType = eventDist(rng);

    // ========================================================
    // CANCEL
    // ========================================================

    if (eventType < 10 && !restingOrders.empty()) {

      std::uniform_int_distribution<size_t> indexDist(0,
                                                      restingOrders.size() - 1);

      size_t index = indexDist(rng);

      uint64_t orderId = restingOrders[index];

      auto start = std::chrono::steady_clock::now();

      auto [response, order] = engine.cancel(symbol, orderId);

      auto end = std::chrono::steady_clock::now();

      uint64_t latency =
          std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
              .count();

      latencies.push_back(latency);

      stats.events++;
      stats.cancels++;

      if (response.status == OrderStatus::CANCELLED) {

        stats.cancelled++;

        restingOrders[index] = restingOrders.back();

        restingOrders.pop_back();
      }

      delete order;

      continue;
    }

    // ========================================================
    // MODIFY
    // ========================================================

    if (eventType < 20 && !restingOrders.empty()) {

      std::uniform_int_distribution<size_t> indexDist(0,
                                                      restingOrders.size() - 1);

      size_t index = indexDist(rng);

      uint64_t orderId = restingOrders[index];

      uint64_t newPrice = midPrice + priceOffsetDist(rng);

      auto start = std::chrono::steady_clock::now();

      auto [response, trades] = engine.modify(symbol, orderId, newPrice, 1);

      auto end = std::chrono::steady_clock::now();

      uint64_t latency =
          std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
              .count();

      latencies.push_back(latency);

      stats.events++;
      stats.modifies++;

      cleanupTrades(trades, stats);

      if (response.status == OrderStatus::FILLED) {

        stats.filled++;

        restingOrders[index] = restingOrders.back();

        restingOrders.pop_back();
      }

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

      auto [response, trades] = engine.execute(symbol, order);

      auto end = std::chrono::steady_clock::now();

      uint64_t latency =
          std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
              .count();

      latencies.push_back(latency);

      stats.events++;
      stats.orders++;
      stats.marketOrders++;

      cleanupTrades(trades, stats);

      if (response.status == OrderStatus::FILLED) {

        stats.filled++;

      } else if (response.status == OrderStatus::PARTIALLY_FILLED) {

        stats.partialFilled++;

      } else if (response.status == OrderStatus::CANCELLED) {

        stats.cancelled++;
      }

      delete order;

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

    auto [response, trades] = engine.execute(symbol, order);

    auto end = std::chrono::steady_clock::now();

    uint64_t latency =
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
            .count();

    latencies.push_back(latency);

    stats.events++;
    stats.orders++;
    stats.limitOrders++;

    cleanupTrades(trades, stats);

    if (response.status == OrderStatus::FILLED) {

      stats.filled++;

      delete order;

    } else if (response.status == OrderStatus::PARTIALLY_FILLED) {

      stats.partialFilled++;
      stats.resting++;

      restingOrders.push_back(order->orderId);

    } else if (response.status == OrderStatus::ACCEPTED) {

      stats.resting++;

      restingOrders.push_back(order->orderId);
    }
  }

  // ==========================================================
  // END SIMULATION
  // ==========================================================

  auto totalEnd = std::chrono::steady_clock::now();

  uint64_t totalNanoseconds =
      std::chrono::duration_cast<std::chrono::nanoseconds>(totalEnd -
                                                           totalStart)
          .count();

  double totalSeconds = static_cast<double>(totalNanoseconds) / 1'000'000'000.0;

  double eventsPerSecond = static_cast<double>(NUM_EVENTS) / totalSeconds;

  // ==========================================================
  // RESULTS
  // ==========================================================

  BenchmarkResult result = calculateResults(latencies, totalNanoseconds);

  std::cout << "\n";
  std::cout << "========================================\n";
  std::cout << "       SIMX MARKET SIMULATION           \n";
  std::cout << "========================================\n";

  std::cout << "Events              : " << NUM_EVENTS << "\n";

  std::cout << "Simulation time     : " << totalSeconds << " sec\n";

  std::cout << "Simulation throughput : " << eventsPerSecond << " events/sec\n";

  // ----------------------------------------------------------
  // Latency
  // ----------------------------------------------------------

  printLatencyResults(result);

  // ----------------------------------------------------------
  // Market statistics
  // ----------------------------------------------------------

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

  // ----------------------------------------------------------
  // Final order book
  // ----------------------------------------------------------

  engine.printOrderBook(symbol);

  return 0;
}