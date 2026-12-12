#ifndef SIMX_BENCHMARK_TRADE_RESULTS_HPP
#define SIMX_BENCHMARK_TRADE_RESULTS_HPP

#include "simx/simx.hpp"

#include <type_traits>
#include <utility>
#include <vector>

template <class Engine, class = void>
inline constexpr bool hasTradeBuffer = false;

template <class Engine>
inline constexpr bool hasTradeBuffer<Engine, std::void_t<decltype(
    std::declval<Engine &>().execute(Instrument{}, std::declval<Order *>(),
                                   std::declval<std::vector<Trade> &>()))>> = true;

// Keep the workload and timing boundaries identical when the baseline predates
// caller-owned trade storage. Legacy result destruction stays outside timing.
template <class Engine>
class BenchmarkTradeResults {
  static constexpr bool reusable = hasTradeBuffer<Engine>;
  std::conditional_t<reusable, std::vector<Trade>, std::vector<Trade *>> trades;

public:
  explicit BenchmarkTradeResults(size_t capacity) {
    if constexpr (reusable) {
      trades.reserve(capacity);
    }
  }

  OrderResponse execute(Engine &engine, Instrument instrument, Order *order) {
    if constexpr (reusable) {
      return engine.execute(instrument, order, trades);
    } else {
      auto [response, fills] = engine.execute(instrument, order);
      trades = std::move(fills);
      return response;
    }
  }

  OrderResponse modify(Engine &engine, Instrument instrument, uint64_t orderId,
                       uint64_t price, uint64_t quantity) {
    if constexpr (reusable) {
      return engine.modify(instrument, orderId, price, quantity, trades);
    } else {
      auto [response, fills] = engine.modify(instrument, orderId, price, quantity);
      trades = std::move(fills);
      return response;
    }
  }

  size_t fillCount() const {
    if constexpr (reusable) {
      return trades.size();
    } else {
      return trades.size() - (!trades.empty() && trades.back() == nullptr);
    }
  }

  void release() {
    if constexpr (!reusable) {
      for (Trade *trade : trades) {
        delete trade;
      }
      std::vector<Trade *>().swap(trades);
    }
  }
};

#endif
