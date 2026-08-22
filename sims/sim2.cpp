#include "simx/simx.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <random>
#include <unordered_map>
#include <vector>

using InstrumentId = uint16_t;

// ============================================================
// Configuration
// ============================================================

constexpr uint64_t NUM_EVENTS = 10'000'000;
constexpr uint64_t SNAPSHOT_INTERVAL = 500'000;

constexpr double INITIAL_PRICE = 100.0;

// Event probabilities
//
//  0 -  7 : CANCEL
//  8 - 12 : MODIFY
// 13 - 20 : MARKET
// 21 - 30 : AGGRESSIVE LIMIT
// 31 - 99 : PASSIVE LIMIT
//
// Approx:
//
// CANCEL             8%
// MODIFY             5%
// MARKET             8%
// AGGRESSIVE LIMIT  10%
// PASSIVE LIMIT     69%

constexpr int CANCEL_END = 8;
constexpr int MODIFY_END = 13;
constexpr int MARKET_END = 21;
constexpr int AGGRESSIVE_LIMIT_END = 31;

// ============================================================
// Statistics
// ============================================================

struct MarketStats {

  uint64_t events = 0;

  uint64_t orders = 0;
  uint64_t limitOrders = 0;
  uint64_t marketOrders = 0;

  uint64_t aggressiveLimitOrders = 0;
  uint64_t passiveLimitOrders = 0;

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
// Benchmark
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

    uint64_t id = order->orderId;

    index[id] = ids.size();

    ids.push_back(id);

    orders[id] = order;
  }

  Order *get(uint64_t orderId) {

    auto it = orders.find(orderId);

    if (it == orders.end())
      return nullptr;

    return it->second;
  }

  Order *remove(uint64_t orderId) {

    auto it = orders.find(orderId);

    if (it == orders.end())
      return nullptr;

    Order *order = it->second;

    size_t removeIndex = index[orderId];

    uint64_t lastId = ids.back();

    ids[removeIndex] = lastId;

    index[lastId] = removeIndex;

    ids.pop_back();

    index.erase(orderId);

    orders.erase(orderId);

    return order;
  }
};

// ============================================================
// Trade processing
// ============================================================

static void processTrades(std::vector<Trade *> &trades, MarketStats &stats,
                          RestingOrderTracker &restingOrders) {

  for (Trade *trade : trades) {

    if (trade == nullptr)
      continue;

    stats.trades++;

    stats.tradedQuantity += trade->quantity;

    // --------------------------------------------------------
    // Existing BUY was consumed
    // --------------------------------------------------------

    Order *buyOrder = restingOrders.get(trade->buyOrderId);

    if (buyOrder != nullptr && buyOrder->remQuantity == 0) {

      restingOrders.remove(trade->buyOrderId);

      delete buyOrder;
    }

    // --------------------------------------------------------
    // Existing SELL was consumed
    // --------------------------------------------------------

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

static uint64_t percentile(const std::vector<uint64_t> &latencies, double p) {

  const size_t n = latencies.size();

  size_t index = static_cast<size_t>(p * static_cast<double>(n - 1));

  return latencies[index];
}

// ============================================================
// Results
// ============================================================

static BenchmarkResult calculateResults(std::vector<uint64_t> &latencies,
                                        uint64_t totalNanoseconds) {

  std::sort(latencies.begin(), latencies.end());

  double totalSeconds = static_cast<double>(totalNanoseconds) / 1'000'000'000.0;

  double averageLatencyNs = 0.0;

  for (uint64_t latency : latencies)
    averageLatencyNs += static_cast<double>(latency);

  averageLatencyNs /= static_cast<double>(latencies.size());

  double eventsPerSecond = static_cast<double>(latencies.size()) / totalSeconds;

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
// Print benchmark
// ============================================================

static void printResults(const BenchmarkResult &result) {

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
  // Instrument
  // ==========================================================

  /*
   * Registry:
   *
   * 0 -> ALPHA
   * 1 -> BETA
   * ...
   *
   * Only the InstrumentId enters the matching path.
   */

  constexpr InstrumentId instrumentId = 0;

  MatchingEngine engine;

  MarketStats stats;

  // ==========================================================
  // RNG
  // ==========================================================

  std::mt19937_64 rng(42);

  std::uniform_int_distribution<int> eventDist(0, 99);

  std::uniform_real_distribution<double> probability(0.0, 1.0);

  // ==========================================================
  // Market state
  // ==========================================================

  double fairPrice = INITIAL_PRICE;

  /*
   * Small price movement.
   *
   * This represents the underlying
   * market's evolving fair value.
   */

  std::normal_distribution<double> priceNoise(0.0, 0.035);

  constexpr double MEAN_REVERSION = 0.002;

  // ==========================================================
  // Price distributions
  // ==========================================================

  /*
   * Most traders stay relatively close
   * to fair value.
   */

  std::normal_distribution<double> nearPriceDistance(0.0, 3.0);

  /*
   * Occasionally somebody has a much
   * lower/higher valuation.
   */

  std::uniform_int_distribution<int> farPriceDistance(10, 100);

  // ==========================================================
  // Quantity
  // ==========================================================

  std::lognormal_distribution<double> quantityDistribution(2.0, 0.8);

  // ==========================================================
  // Order IDs
  // ==========================================================

  uint64_t nextOrderId = 1;

  // ==========================================================
  // Resting orders
  // ==========================================================

  RestingOrderTracker restingOrders;

  restingOrders.reserve(NUM_EVENTS / 2);

  // ==========================================================
  // Latencies
  // ==========================================================

  std::vector<uint64_t> latencies;

  latencies.reserve(NUM_EVENTS);

  // ==========================================================
  // Activity regime
  // ==========================================================

  /*
   * 1.0 = normal
   * 2.0 = active
   * 3.0 = very active
   */

  double activity = 1.0;

  uint64_t activityRemaining = 0;

  // ==========================================================
  // Snapshot
  // ==========================================================

  auto printSnapshot = [&](uint64_t event) {
    if (SNAPSHOT_INTERVAL == 0)
      return;

    if ((event + 1) % SNAPSHOT_INTERVAL != 0)
      return;

    std::cout << "\n";

    std::cout << "========================================\n";

    std::cout << "ORDER BOOK SNAPSHOT @ " << event + 1 << " EVENTS\n";

    std::cout << "========================================\n";

    std::cout << std::fixed << std::setprecision(4);

    std::cout << "Instrument ID : " << instrumentId << "\n";

    std::cout << "Instrument    : " << INSTRUMENT_REGISTRY[instrumentId]
              << "\n";

    std::cout << "Fair price    : " << fairPrice << "\n";

    std::cout << "Resting orders : " << restingOrders.size() << "\n";

    std::cout << "\n";

    engine.printOrderBook(instrumentId);
  };

  // ==========================================================
  // START
  // ==========================================================

  auto totalStart = std::chrono::steady_clock::now();

  // ==========================================================
  // EVENT LOOP
  // ==========================================================

  for (uint64_t event = 0; event < NUM_EVENTS; ++event) {

    // ========================================================
    // Update fair price
    // ========================================================

    fairPrice += MEAN_REVERSION * (INITIAL_PRICE - fairPrice) + priceNoise(rng);

    fairPrice = std::max(1.0, fairPrice);

    // ========================================================
    // Activity regime
    // ========================================================

    if (activityRemaining > 0) {

      activityRemaining--;

    } else {

      /*
       * Occasionally enter a
       * high-activity regime.
       */

      if (probability(rng) < 0.002) {

        activity = 2.0;

        activityRemaining = 500 + (rng() % 2000);

      } else {

        activity = 1.0;
      }
    }

    // ========================================================
    // Event selection
    // ========================================================

    int eventType = eventDist(rng);

    /*
     * During high activity:
     *
     * More aggressive events.
     */

    if (activity > 1.0) {

      if (probability(rng) < 0.15) {

        eventType = 13 + (rng() % 18);
      }
    }

    // ========================================================
    // CANCEL
    // ========================================================

    if (eventType < CANCEL_END && !restingOrders.empty()) {

      uint64_t orderId = restingOrders.randomId(rng);

      auto start = std::chrono::steady_clock::now();

      auto [response, order] = engine.cancel(instrumentId, orderId);

      auto end = std::chrono::steady_clock::now();

      latencies.push_back(
          std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
              .count());

      stats.events++;

      stats.cancels++;

      if (response.status == OrderStatus::CANCELLED) {

        stats.cancelled++;

        restingOrders.remove(orderId);

        delete order;
      }

      printSnapshot(event);

      continue;
    }

    // ========================================================
    // MODIFY
    // ========================================================

    if (eventType < MODIFY_END && !restingOrders.empty()) {

      uint64_t orderId = restingOrders.randomId(rng);

      /*
       * Modified price stays close
       * to fair value.
       */

      double distance = std::abs(nearPriceDistance(rng));

      uint64_t newPrice;

      if (probability(rng) < 0.5) {

        newPrice = static_cast<uint64_t>(std::max(1.0, fairPrice - distance));

      } else {

        newPrice = static_cast<uint64_t>(fairPrice + distance);
      }

      /*
       * Quantity is also changed.
       */

      uint64_t newQuantity = std::max<uint64_t>(
          1, static_cast<uint64_t>(quantityDistribution(rng)));

      newQuantity = std::min<uint64_t>(newQuantity, 1000);

      auto start = std::chrono::steady_clock::now();

      auto [response, trades] =
          engine.modify(instrumentId, orderId, newPrice, newQuantity);

      auto end = std::chrono::steady_clock::now();

      latencies.push_back(
          std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
              .count());

      stats.events++;

      stats.modifies++;

      processTrades(trades, stats, restingOrders);

      if (response.status == OrderStatus::FILLED) {

        stats.filled++;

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

    if (eventType < MARKET_END) {

      Side side = (probability(rng) < 0.5) ? Side::BUY : Side::SELL;

      /*
       * Market orders have somewhat
       * larger sizes.
       */

      uint64_t quantity = std::max<uint64_t>(
          1, static_cast<uint64_t>(quantityDistribution(rng) * 1.5));

      quantity = std::min<uint64_t>(quantity, 2000);

      Order *order =
          new Order(nextOrderId++, side, OrderType::MARKET, 0, quantity, event);

      auto start = std::chrono::steady_clock::now();

      auto [response, trades] = engine.execute(instrumentId, order);

      auto end = std::chrono::steady_clock::now();

      latencies.push_back(
          std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
              .count());

      stats.events++;

      stats.orders++;

      stats.marketOrders++;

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

    Side side = (probability(rng) < 0.5) ? Side::BUY : Side::SELL;

    uint64_t quantity =
        std::max<uint64_t>(1, static_cast<uint64_t>(quantityDistribution(rng)));

    quantity = std::min<uint64_t>(quantity, 1000);

    bool aggressive = eventType < AGGRESSIVE_LIMIT_END;

    double distance;

    // ========================================================
    // Price selection
    // ========================================================

    if (aggressive) {

      /*
       * Aggressive trader wants
       * execution.
       */

      distance = std::abs(nearPriceDistance(rng));

      distance = std::max(distance, 0.5);

    } else {

      /*
       * 90% near market.
       * 10% far away.
       */

      if (probability(rng) < 0.90) {

        distance = std::abs(nearPriceDistance(rng));

        distance = std::max(distance, 0.5);

      } else {

        distance = static_cast<double>(farPriceDistance(rng));
      }
    }

    uint64_t price;

    if (aggressive) {

      /*
       * Aggressive BUY:
       * price above fair value
       *
       * Aggressive SELL:
       * price below fair value
       */

      if (side == Side::BUY) {

        price = static_cast<uint64_t>(fairPrice + distance);

      } else {

        price = static_cast<uint64_t>(std::max(1.0, fairPrice - distance));
      }

      stats.aggressiveLimitOrders++;

    } else {

      /*
       * Passive liquidity.
       */

      if (side == Side::BUY) {

        price = static_cast<uint64_t>(std::max(1.0, fairPrice - distance));

      } else {

        price = static_cast<uint64_t>(fairPrice + distance);
      }

      stats.passiveLimitOrders++;
    }

    Order *order = new Order(nextOrderId++, side, OrderType::LIMIT, price,
                             quantity, event);

    auto start = std::chrono::steady_clock::now();

    auto [response, trades] = engine.execute(instrumentId, order);

    auto end = std::chrono::steady_clock::now();

    latencies.push_back(
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
            .count());

    stats.events++;

    stats.orders++;

    stats.limitOrders++;

    /*
     * Incoming order may have
     * consumed existing liquidity.
     */

    processTrades(trades, stats, restingOrders);

    // ========================================================
    // FILLED
    // ========================================================

    if (response.status == OrderStatus::FILLED) {

      stats.filled++;

      delete order;

      printSnapshot(event);

      continue;
    }

    // ========================================================
    // PARTIALLY FILLED
    // ========================================================

    if (response.status == OrderStatus::PARTIALLY_FILLED) {

      stats.partialFilled++;

      stats.resting++;

      restingOrders.add(order);

      printSnapshot(event);

      continue;
    }

    // ========================================================
    // ACCEPTED / RESTING
    // ========================================================

    if (response.status == OrderStatus::ACCEPTED) {

      stats.resting++;

      restingOrders.add(order);

      printSnapshot(event);

      continue;
    }

    // ========================================================
    // Anything else
    // ========================================================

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
  // Results
  // ==========================================================

  BenchmarkResult result = calculateResults(latencies, totalNanoseconds);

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

  printResults(result);

  // ==========================================================
  // Statistics
  // ==========================================================

  std::cout << "\n";

  std::cout << "----------------------------------------\n";

  std::cout << "Market Statistics\n";

  std::cout << "----------------------------------------\n";

  std::cout << "Orders              : " << stats.orders << "\n";

  std::cout << "Limit orders        : " << stats.limitOrders << "\n";

  std::cout << "  Passive limits    : " << stats.passiveLimitOrders << "\n";

  std::cout << "  Aggressive limits : " << stats.aggressiveLimitOrders << "\n";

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
  // Final book
  // ==========================================================

  engine.printOrderBook(instrumentId);

  return 0;
}