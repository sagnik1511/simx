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

static void cleanupTrades(std::vector<Trade *> &trades) {
  for (Trade *trade : trades) {
    delete trade;
  }
}

static uint64_t percentile(const std::vector<uint64_t> &sortedLatencies,
                           double percentile) {
  const size_t n = sortedLatencies.size();

  size_t index = static_cast<size_t>(percentile * static_cast<double>(n - 1));

  return sortedLatencies[index];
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

static void printResults(const BenchmarkResult &result) {
  std::cout << "\n";

  std::cout << "========================================\n";

  std::cout << "       MATCHING ENGINE BENCHMARK        \n";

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

  std::cout << "Throughput    : " << result.throughput << " matches/sec\n";

  std::cout << "========================================\n";
}

int main() {

  constexpr uint64_t NUM_MATCHES = 1'000'0000;

  const std::string symbol = "AAPL";

  MatchingEngine engine;

  /*
   * One uint64_t per measured execute().
   *
   * 1,000,000 * 8 bytes = ~8 MB.
   */
  std::vector<uint64_t> latencies;

  latencies.reserve(NUM_MATCHES);

  /*
   * --------------------------------------------------------
   * Total benchmark time
   * --------------------------------------------------------
   */

  auto totalStart = std::chrono::steady_clock::now();

  /*
   * --------------------------------------------------------
   * Benchmark
   * --------------------------------------------------------
   *
   * Every iteration:
   *
   * BUY  @ 100 → rests
   * SELL @ 100 → matches BUY
   *
   * We measure only the SELL execute().
   */

  for (uint64_t i = 0; i < NUM_MATCHES; ++i) {

    /*
     * ----------------------------------------------------
     * Resting BUY
     * ----------------------------------------------------
     */

    Order *buy = new Order(2 * i, Side::BUY, OrderType::LIMIT, 100, 1, 2 * i);

    engine.execute(symbol, buy);

    /*
     * ----------------------------------------------------
     * Incoming SELL
     * ----------------------------------------------------
     */

    Order *sell =
        new Order(2 * i + 1, Side::SELL, OrderType::LIMIT, 100, 1, 2 * i + 1);

    /*
     * ----------------------------------------------------
     * Measure execute()
     * ----------------------------------------------------
     */

    auto start = std::chrono::steady_clock::now();

    auto trades = engine.execute(symbol, sell);

    auto end = std::chrono::steady_clock::now();

    uint64_t latency =
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
            .count();

    latencies.push_back(latency);

    /*
     * ----------------------------------------------------
     * Cleanup
     * ----------------------------------------------------
     */

    cleanupTrades(trades);

    delete buy;
    delete sell;
  }

  /*
   * --------------------------------------------------------
   * Total benchmark time
   * --------------------------------------------------------
   */

  auto totalEnd = std::chrono::steady_clock::now();

  uint64_t totalNanoseconds =
      std::chrono::duration_cast<std::chrono::nanoseconds>(totalEnd -
                                                           totalStart)
          .count();

  /*
   * --------------------------------------------------------
   * Calculate + print
   * --------------------------------------------------------
   */

  BenchmarkResult result = calculateResults(latencies, totalNanoseconds);

  printResults(result);

  return 0;
}