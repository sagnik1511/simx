#include "simx/simx.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

struct BenchmarkResult {
  uint64_t minLatencyNs;
  uint64_t p50Ns;
  uint64_t p90Ns;
  uint64_t p95Ns;
  uint64_t p99Ns;
  uint64_t p999Ns;
  uint64_t maxLatencyNs;

  double totalSeconds;
  double throughput;
  double averageLatencyNs;
};

// ------------------------------------------------------------
// Helpers
// ------------------------------------------------------------

static void cleanupTrades(std::vector<Trade *> &trades) {
  for (Trade *trade : trades) {
    delete trade;
  }
}

static uint64_t percentile(const std::vector<uint64_t> &latencies, double p) {

  const size_t n = latencies.size();

  size_t index = static_cast<size_t>(p * static_cast<double>(n - 1));

  return latencies[index];
}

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

  double throughput = static_cast<double>(n) / totalSeconds;

  return {latencies.front(),
          percentile(latencies, 0.50),
          percentile(latencies, 0.90),
          percentile(latencies, 0.95),
          percentile(latencies, 0.99),
          percentile(latencies, 0.999),
          latencies.back(),
          totalSeconds,
          throughput,
          averageLatencyNs};
}

static void printResults(const std::string &name,
                         const BenchmarkResult &result) {

  std::cout << "\n";
  std::cout << "========================================\n";
  std::cout << name << "\n";
  std::cout << "========================================\n";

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

  std::cout << "Throughput    : " << result.throughput << " ops/sec\n";

  std::cout << "========================================\n";
}

// ============================================================
// 1. LIMIT ORDER MATCHING
// ============================================================

static BenchmarkResult benchmarkLimitMatching(uint64_t numOrders,
                                              const std::string &symbol) {

  MatchingEngine engine;

  std::vector<uint64_t> latencies;
  latencies.reserve(numOrders);

  auto totalStart = std::chrono::steady_clock::now();

  for (uint64_t i = 0; i < numOrders; ++i) {

    // Resting BUY
    Order *buy = new Order(2 * i, Side::BUY, OrderType::LIMIT, 100, 1, 2 * i);

    engine.execute(symbol, buy);

    // Incoming SELL
    Order *sell =
        new Order(2 * i + 1, Side::SELL, OrderType::LIMIT, 100, 1, 2 * i + 1);

    // Measure matching only
    auto start = std::chrono::steady_clock::now();

    auto [response, trades] = engine.execute(symbol, sell);

    auto end = std::chrono::steady_clock::now();

    uint64_t latency =
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
            .count();

    latencies.push_back(latency);

    cleanupTrades(trades);

    delete buy;
    delete sell;
  }

  auto totalEnd = std::chrono::steady_clock::now();

  uint64_t totalNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                         totalEnd - totalStart)
                         .count();

  return calculateResults(latencies, totalNs);
}

// ============================================================
// 2. CANCEL
// ============================================================

static BenchmarkResult benchmarkCancel(uint64_t numOrders,
                                       const std::string &symbol) {

  MatchingEngine engine;

  std::vector<uint64_t> latencies;
  latencies.reserve(numOrders);

  auto totalStart = std::chrono::steady_clock::now();

  for (uint64_t i = 0; i < numOrders; ++i) {

    /*
     * Create a resting order first.
     *
     * We don't measure this.
     */

    Order *order = new Order(i, Side::BUY, OrderType::LIMIT, 100, 1, i);

    engine.execute(symbol, order);

    /*
     * Measure CANCEL only.
     */

    auto start = std::chrono::steady_clock::now();

    auto [response, cancelledOrder] = engine.cancel(symbol, i);

    auto end = std::chrono::steady_clock::now();

    uint64_t latency =
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
            .count();

    latencies.push_back(latency);

    /*
     * cancel() returns the Order* so we own/delete it.
     */

    delete cancelledOrder;
  }

  auto totalEnd = std::chrono::steady_clock::now();

  uint64_t totalNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                         totalEnd - totalStart)
                         .count();

  return calculateResults(latencies, totalNs);
}

// ============================================================
// 3. MODIFY
// ============================================================

static BenchmarkResult benchmarkModify(uint64_t numOrders,
                                       const std::string &symbol) {

  MatchingEngine engine;

  std::vector<uint64_t> latencies;
  latencies.reserve(numOrders);

  auto totalStart = std::chrono::steady_clock::now();

  for (uint64_t i = 0; i < numOrders; ++i) {

    /*
     * Create a resting order.
     *
     * This is setup and NOT measured.
     */

    Order *order = new Order(i, Side::BUY, OrderType::LIMIT, 100, 1, i);

    engine.execute(symbol, order);

    /*
     * Modify:
     *
     * 100 -> 101
     *
     * There is no SELL at 101, so the modified
     * order should simply rest at 101.
     */

    auto start = std::chrono::steady_clock::now();

    auto [response, trades] = engine.modify(symbol, i, 101, 1);

    auto end = std::chrono::steady_clock::now();

    uint64_t latency =
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
            .count();

    latencies.push_back(latency);

    cleanupTrades(trades);

    /*
     * Cancel the modified order so that:
     *
     * 1. The book doesn't grow.
     * 2. We don't leave orders behind.
     *
     * This cancellation is NOT measured.
     */

    auto [cancelResponse, cancelledOrder] = engine.cancel(symbol, i);

    delete cancelledOrder;
  }

  auto totalEnd = std::chrono::steady_clock::now();

  uint64_t totalNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                         totalEnd - totalStart)
                         .count();

  return calculateResults(latencies, totalNs);
}

// ============================================================
// 4. MARKET ORDER
// ============================================================

static BenchmarkResult benchmarkMarketOrders(uint64_t numOrders,
                                             const std::string &symbol) {

  MatchingEngine engine;

  std::vector<uint64_t> latencies;
  latencies.reserve(numOrders);

  auto totalStart = std::chrono::steady_clock::now();

  for (uint64_t i = 0; i < numOrders; ++i) {

    /*
     * Create a resting ASK.
     *
     * Not measured.
     */

    Order *sell = new Order(2 * i, Side::SELL, OrderType::LIMIT, 100, 1, 2 * i);

    engine.execute(symbol, sell);

    /*
     * Incoming MARKET BUY.
     *
     * This should immediately match the ASK.
     */

    Order *marketBuy = new Order(2 * i + 1, Side::BUY, OrderType::MARKET,
                                 0, // ignored for market order
                                 1, 2 * i + 1);

    auto start = std::chrono::steady_clock::now();

    auto [response, trades] = engine.execute(symbol, marketBuy);

    auto end = std::chrono::steady_clock::now();

    uint64_t latency =
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
            .count();

    latencies.push_back(latency);

    cleanupTrades(trades);

    delete sell;
    delete marketBuy;
  }

  auto totalEnd = std::chrono::steady_clock::now();

  uint64_t totalNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                         totalEnd - totalStart)
                         .count();

  return calculateResults(latencies, totalNs);
}

// ============================================================
// MAIN
// ============================================================

int main() {

  /*
   * Start smaller while developing.
   *
   * Once everything looks correct:
   *
   * 1'000'000
   *
   * Then:
   *
   * 10'000'000
   */

  constexpr uint64_t NUM_ORDERS = 1'000'000'0;

  const std::string symbol = "AAPL";

  std::cout << "\n";
  std::cout << "========================================\n";
  std::cout << "       SIMX MATCHING ENGINE TEST        \n";
  std::cout << "========================================\n";

  std::cout << "Orders per benchmark : " << NUM_ORDERS << "\n";

  std::cout << "Symbol               : " << symbol << "\n";

  /*
   * ----------------------------------------------------------
   * LIMIT MATCH
   * ----------------------------------------------------------
   */

  auto limitResult = benchmarkLimitMatching(NUM_ORDERS, symbol);

  printResults("LIMIT ORDER MATCHING", limitResult);

  /*
   * ----------------------------------------------------------
   * CANCEL
   * ----------------------------------------------------------
   */

  auto cancelResult = benchmarkCancel(NUM_ORDERS, symbol);

  printResults("ORDER CANCEL", cancelResult);

  /*
   * ----------------------------------------------------------
   * MODIFY
   * ----------------------------------------------------------
   */

  auto modifyResult = benchmarkModify(NUM_ORDERS, symbol);

  printResults("ORDER MODIFY", modifyResult);

  /*
   * ----------------------------------------------------------
   * MARKET ORDER
   * ----------------------------------------------------------
   */

  auto marketResult = benchmarkMarketOrders(NUM_ORDERS, symbol);

  printResults("MARKET ORDER MATCHING", marketResult);

  return 0;
}