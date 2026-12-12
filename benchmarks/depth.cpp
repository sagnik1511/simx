#include "benchmarks/trade_results.hpp"
#include <algorithm>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <vector>

using Clock = std::chrono::steady_clock;

void printTiming(const char* name, std::vector<double>& timings) {
  std::sort(timings.begin(), timings.end());
  const auto last = timings.size() - 1;
  std::cout << name << ' ' << timings[last * 50 / 100] << ' '
            << timings[last * 99 / 100] << ' ' << timings[last * 999 / 1000] << '\n';
}

int main() {
  constexpr std::size_t kPriceLevels = 512;
  constexpr std::size_t kOrdersPerLevel = 16;
  constexpr std::size_t kBatch = 256;
  constexpr std::size_t kBatches = 4'096;
  MatchingEngine engine;
  BenchmarkTradeResults<MatchingEngine> warmTrades(0);
  std::vector<Order> anchors;
  anchors.reserve(kPriceLevels * kOrdersPerLevel);
  for (std::size_t i = 0; i < kPriceLevels * kOrdersPerLevel; ++i) {
    anchors.emplace_back(i, Side::BUY, OrderType::LIMIT, 1000 + i / kOrdersPerLevel, 1, 0);
    warmTrades.execute(engine, 0, &anchors.back());
    warmTrades.release();
  }

  std::vector<double> timings;
  timings.reserve(kBatches);
  for (std::size_t batch = 0; batch < kBatches; ++batch) {
    const auto start = Clock::now();
    for (std::size_t entry = 0; entry < kBatch; ++entry) {
      const auto i = batch * kBatch + entry;
      const uint64_t level = (i * 41) % kPriceLevels;
      Order probe{anchors.size() + i, Side::BUY, OrderType::LIMIT, 1000 + level, 1, 0};
      warmTrades.execute(engine, 0, &probe);
      warmTrades.release();
      if (engine.cancel(0, probe.orderId).second != &probe) {
        return 1;
      }
    }
    const auto elapsed = Clock::now() - start;
    timings.push_back(std::chrono::duration<double, std::nano>(elapsed).count() / kBatch);
  }
  printTiming("Resting add+cancel", timings);

  constexpr std::size_t kSweepDepth = 16;
  constexpr std::size_t kSweeps = 100'000;
  MatchingEngine sweepEngine;
  BenchmarkTradeResults<MatchingEngine> sweepTrades(kSweepDepth);
  std::vector<Order> resting;
  resting.reserve(kSweepDepth);
  timings.clear();
  timings.reserve(kSweeps);
  std::size_t fillCount = 0;
  for (std::size_t i = 0; i < kSweeps; ++i) {
    for (std::size_t j = 0; j < kSweepDepth; ++j) {
      resting.emplace_back(i * (kSweepDepth + 1) + j, Side::SELL,
                           OrderType::LIMIT, 1000 + j, 1, 0);
      sweepTrades.execute(sweepEngine, 0, &resting.back());
      sweepTrades.release();
    }
    Order taker{i * (kSweepDepth + 1) + kSweepDepth, Side::BUY, OrderType::MARKET,
                0, kSweepDepth, 0};
    const auto start = Clock::now();
    const auto report = sweepTrades.execute(sweepEngine, 0, &taker);
    const auto elapsed = Clock::now() - start;
    timings.push_back(std::chrono::duration<double, std::nano>(elapsed).count());
    fillCount += sweepTrades.fillCount();
    if (report.status != OrderStatus::FILLED) {
      return 1;
    }
    sweepTrades.release();
    resting.clear();
  }
  printTiming("16-fill market sweep", timings);
  return fillCount == kSweeps * kSweepDepth ? 0 : 1;
}
