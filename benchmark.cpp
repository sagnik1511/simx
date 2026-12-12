#include "benchmarks/trade_results.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <vector>

using InstrumentId = uint16_t;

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
                                              InstrumentId instrumentId) {

  MatchingEngine engine;
  BenchmarkTradeResults<MatchingEngine> trades(1);

  std::vector<uint64_t> latencies;
  latencies.reserve(numOrders);

  auto totalStart = std::chrono::steady_clock::now();

  for (uint64_t i = 0; i < numOrders; ++i) {

    // --------------------------------------------------------
    // Resting BUY
    // Setup - NOT measured
    // --------------------------------------------------------

    Order *buy = new Order(2 * i, Side::BUY, OrderType::LIMIT, 100, 1, 2 * i);

    trades.execute(engine, instrumentId, buy);
    trades.release();

    // --------------------------------------------------------
    // Incoming SELL
    // This is the operation being measured
    // --------------------------------------------------------

    Order *sell =
        new Order(2 * i + 1, Side::SELL, OrderType::LIMIT, 100, 1, 2 * i + 1);

    auto start = std::chrono::steady_clock::now();

    trades.execute(engine, instrumentId, sell);

    auto end = std::chrono::steady_clock::now();

    uint64_t latency =
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
            .count();

    latencies.push_back(latency);

    trades.release();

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
                                       InstrumentId instrumentId) {

  MatchingEngine engine;
  BenchmarkTradeResults<MatchingEngine> trades(1);

  std::vector<uint64_t> latencies;
  latencies.reserve(numOrders);

  auto totalStart = std::chrono::steady_clock::now();

  for (uint64_t i = 0; i < numOrders; ++i) {

    // --------------------------------------------------------
    // Create resting order
    // Setup - NOT measured
    // --------------------------------------------------------

    Order *order = new Order(i, Side::BUY, OrderType::LIMIT, 100, 1, i);

    trades.execute(engine, instrumentId, order);
    trades.release();

    // --------------------------------------------------------
    // Measure CANCEL only
    // --------------------------------------------------------

    auto start = std::chrono::steady_clock::now();

    auto [response, cancelledOrder] = engine.cancel(instrumentId, i);

    auto end = std::chrono::steady_clock::now();

    uint64_t latency =
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
            .count();

    latencies.push_back(latency);

    // cancel() returns ownership of the order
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
                                       InstrumentId instrumentId) {

  MatchingEngine engine;
  BenchmarkTradeResults<MatchingEngine> trades(1);

  std::vector<uint64_t> latencies;
  latencies.reserve(numOrders);

  auto totalStart = std::chrono::steady_clock::now();

  for (uint64_t i = 0; i < numOrders; ++i) {

    // --------------------------------------------------------
    // Create resting order
    // Setup - NOT measured
    // --------------------------------------------------------

    Order *order = new Order(i, Side::BUY, OrderType::LIMIT, 100, 1, i);

    trades.execute(engine, instrumentId, order);
    trades.release();

    // --------------------------------------------------------
    // Modify
    //
    // 100 -> 101
    //
    // There is no SELL at 101, so the order remains resting.
    // --------------------------------------------------------

    auto start = std::chrono::steady_clock::now();

    trades.modify(engine, instrumentId, i, 101, 1);

    auto end = std::chrono::steady_clock::now();

    uint64_t latency =
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
            .count();

    latencies.push_back(latency);

    trades.release();

    // --------------------------------------------------------
    // Cleanup
    //
    // This cancellation is NOT measured.
    // --------------------------------------------------------

    auto [cancelResponse, cancelledOrder] = engine.cancel(instrumentId, i);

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
                                             InstrumentId instrumentId) {

  MatchingEngine engine;
  BenchmarkTradeResults<MatchingEngine> trades(1);

  std::vector<uint64_t> latencies;
  latencies.reserve(numOrders);

  auto totalStart = std::chrono::steady_clock::now();

  for (uint64_t i = 0; i < numOrders; ++i) {

    // --------------------------------------------------------
    // Create resting ASK
    // Setup - NOT measured
    // --------------------------------------------------------

    Order *sell = new Order(2 * i, Side::SELL, OrderType::LIMIT, 100, 1, 2 * i);

    trades.execute(engine, instrumentId, sell);
    trades.release();

    // --------------------------------------------------------
    // Incoming MARKET BUY
    // --------------------------------------------------------

    Order *marketBuy =
        new Order(2 * i + 1, Side::BUY, OrderType::MARKET, 0, 1, 2 * i + 1);

    auto start = std::chrono::steady_clock::now();

    trades.execute(engine, instrumentId, marketBuy);

    auto end = std::chrono::steady_clock::now();

    uint64_t latency =
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
            .count();

    latencies.push_back(latency);

    trades.release();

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

#ifndef SIMX_BENCHMARK_ORDERS
#define SIMX_BENCHMARK_ORDERS 10'000'000
#endif

int main() {

  constexpr uint64_t NUM_ORDERS = SIMX_BENCHMARK_ORDERS;

  // ----------------------------------------------------------
  // Benchmark a single instrument.
  //
  // InstrumentId 0 corresponds to:
  //
  // INSTRUMENT_REGISTRY[0] -> "ALPHA"
  // ----------------------------------------------------------

  constexpr InstrumentId instrumentId = 0;

  std::cout << "\n";
  std::cout << "========================================\n";
  std::cout << "       SIMX MATCHING ENGINE TEST        \n";
  std::cout << "========================================\n";

  std::cout << "Orders per benchmark : " << NUM_ORDERS << "\n";

  std::cout << "Instrument ID        : " << instrumentId << "\n";

  std::cout << "Instrument           : " << INSTRUMENT_REGISTRY[instrumentId]
            << "\n";

  // ----------------------------------------------------------
  // LIMIT MATCH
  // ----------------------------------------------------------

  auto limitResult = benchmarkLimitMatching(NUM_ORDERS, instrumentId);

  printResults("LIMIT ORDER MATCHING", limitResult);

  // ----------------------------------------------------------
  // CANCEL
  // ----------------------------------------------------------

  auto cancelResult = benchmarkCancel(NUM_ORDERS, instrumentId);

  printResults("ORDER CANCEL", cancelResult);

  // ----------------------------------------------------------
  // MODIFY
  // ----------------------------------------------------------

  auto modifyResult = benchmarkModify(NUM_ORDERS, instrumentId);

  printResults("ORDER MODIFY", modifyResult);

  // ----------------------------------------------------------
  // MARKET ORDER
  // ----------------------------------------------------------

  auto marketResult = benchmarkMarketOrders(NUM_ORDERS, instrumentId);

  printResults("MARKET ORDER MATCHING", marketResult);

  return 0;
}