#include "benchmarks/trade_results.hpp"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <vector>

using Clock = std::chrono::steady_clock;
using Results = BenchmarkTradeResults<MatchingEngine>;

[[gnu::noinline]] OrderResponse takeSweep(MatchingEngine &engine, Order &taker,
                                          Results &results) {
  return results.execute(engine, 0, &taker);
}

int main() {
  constexpr size_t depth = 16;
  MatchingEngine engine;
  Results results(depth);
  std::vector<Order> resting;
  resting.reserve(depth);
  const auto end = Clock::now() + std::chrono::seconds(9);
  size_t sweeps = 0;

  do {
    for (size_t batch = 0; batch < 256; ++batch, ++sweeps) {
      const auto firstId = sweeps * (depth + 1);
      for (size_t level = 0; level < depth; ++level) {
        resting.emplace_back(firstId + level, Side::SELL, OrderType::LIMIT,
                             1000 + level, 1, 0);
        if (results.execute(engine, 0, &resting.back()).status != OrderStatus::ACCEPTED) {
          std::abort();
        }
        results.release();
      }

      Order taker{firstId + depth, Side::BUY, OrderType::MARKET, 0, depth, 0};
      const auto report = takeSweep(engine, taker, results);
      if (report.status != OrderStatus::FILLED || results.fillCount() != depth) {
        std::abort();
      }
      results.release();
      resting.clear();
    }
  } while (Clock::now() < end);

  std::cout << "16-fill sweeps completed " << sweeps << '\n';
}
