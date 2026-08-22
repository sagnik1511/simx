#include "simx/simx.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <random>
#include <unordered_map>
#include <vector>

// ============================================================
// SIM3
//
// Multi-instrument market simulator.
//
// Goals:
//   - Multiple correlated instruments
//   - Common market factor + idiosyncratic price movement
//   - Persistent order-flow imbalance
//   - Activity / volatility regimes
//   - Passive + aggressive limits
//   - Market orders
//   - Cancels and modifies
//   - Instrument-local resting-order tracking
//   - Price formation around each instrument's fair value
//
// This is still a synthetic market model, not a calibrated replay
// of a real exchange.
// ============================================================

using Instrument = uint16_t;

constexpr uint64_t NUM_EVENTS = 10'000'000;
constexpr uint64_t SNAPSHOT_INTERVAL = 1'000'000;

constexpr size_t NUM_INSTRUMENTS = 8;

constexpr double PRICE_SCALE = 100.0;

// ------------------------------------------------------------
// Instrument registry
// ------------------------------------------------------------

struct InstrumentState {
  Instrument id;
  const char *name;

  double initialPrice;
  double fairPrice;

  // Volatility is instrument-specific.
  double volatility;

  // Correlation to the common market factor.
  double beta;

  // Current activity regime.
  double activity;
  uint64_t activityRemaining = 0;

  // Persistent order-flow imbalance.
  // Positive -> more BUY pressure.
  // Negative -> more SELL pressure.
  double flowImbalance = 0.0;
};

static constexpr std::array<InstrumentState, NUM_INSTRUMENTS>
    INITIAL_INSTRUMENTS = {{
        {0, "ALPHA", 100.0, 100.0, 0.035, 1.00, 1.0, 0, 0.0},
        {1, "BETA", 250.0, 250.0, 0.055, 1.15, 1.0, 0, 0.0},
        {2, "GAMMA", 75.0, 75.0, 0.025, 0.85, 1.0, 0, 0.0},
        {3, "DELTA", 500.0, 500.0, 0.070, 1.30, 1.0, 0, 0.0},
        {4, "EPSILON", 40.0, 40.0, 0.020, 0.70, 1.0, 0, 0.0},
        {5, "ZETA", 150.0, 150.0, 0.045, 1.05, 1.0, 0, 0.0},
        {6, "ETA", 800.0, 800.0, 0.090, 1.40, 1.0, 0, 0.0},
        {7, "THETA", 60.0, 60.0, 0.030, 0.90, 1.0, 0, 0.0},
    }};

// ============================================================
// Event probabilities
//
// Normal regime:
//   CANCEL             10%
//   MODIFY              7%
//   MARKET             10%
//   AGGRESSIVE LIMIT    8%
//   PASSIVE LIMIT      65%
//
// These are intentionally configurable rather than claiming to
// represent one particular real exchange.
// ============================================================

constexpr int CANCEL_END = 10;
constexpr int MODIFY_END = 17;
constexpr int MARKET_END = 27;
constexpr int AGGRESSIVE_LIMIT_END = 35;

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

  std::array<uint64_t, NUM_INSTRUMENTS> eventsByInstrument{};
  std::array<uint64_t, NUM_INSTRUMENTS> ordersByInstrument{};
  std::array<uint64_t, NUM_INSTRUMENTS> tradesByInstrument{};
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

static uint64_t percentile(const std::vector<uint64_t> &latencies, double p) {
  const size_t n = latencies.size();
  const size_t index = static_cast<size_t>(p * static_cast<double>(n - 1));
  return latencies[index];
}

static BenchmarkResult calculateResults(std::vector<uint64_t> &latencies,
                                        uint64_t totalNanoseconds) {
  std::sort(latencies.begin(), latencies.end());

  double totalSeconds = static_cast<double>(totalNanoseconds) / 1'000'000'000.0;

  double averageLatencyNs = 0.0;

  for (uint64_t latency : latencies)
    averageLatencyNs += static_cast<double>(latency);

  averageLatencyNs /= static_cast<double>(latencies.size());

  double eventsPerSecond = static_cast<double>(latencies.size()) / totalSeconds;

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
// Resting order tracker
//
// Instrument is part of the key so the simulator can maintain
// independent active-order populations for each book.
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

  Order *get(uint64_t orderId) {
    auto it = orders.find(orderId);

    if (it == orders.end())
      return nullptr;

    return it->second;
  }

  void add(Order *order) {
    const uint64_t id = order->orderId;

    index[id] = ids.size();
    ids.push_back(id);
    orders[id] = order;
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

    // Existing BUY was consumed.
    Order *buyOrder = restingOrders.get(trade->buyOrderId);

    if (buyOrder != nullptr && buyOrder->remQuantity == 0) {
      restingOrders.remove(trade->buyOrderId);
      delete buyOrder;
    }

    // Existing SELL was consumed.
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
// Main
// ============================================================

int main() {

  MatchingEngine engine;

  MarketStats stats;

  std::array<InstrumentState, NUM_INSTRUMENTS> instruments =
      INITIAL_INSTRUMENTS;

  // One active-order population per instrument.
  std::array<RestingOrderTracker, NUM_INSTRUMENTS> restingOrders;

  for (auto &tracker : restingOrders)
    tracker.reserve(NUM_EVENTS / 2 / NUM_INSTRUMENTS);

  // ==========================================================
  // RNG
  // ==========================================================

  std::mt19937_64 rng(42);

  std::uniform_int_distribution<int> eventDist(0, 99);

  std::uniform_real_distribution<double> probability(0.0, 1.0);

  std::uniform_int_distribution<size_t> instrumentDist(0, NUM_INSTRUMENTS - 1);

  // Common market factor.
  std::normal_distribution<double> marketShock(0.0, 1.0);

  // Idiosyncratic instrument shock.
  std::normal_distribution<double> idioShock(0.0, 1.0);

  // Persistent order-flow shock.
  std::normal_distribution<double> flowShock(0.0, 0.12);

  // Price placement around fair value.
  std::normal_distribution<double> nearPriceDistance(0.0, 3.0);

  std::uniform_int_distribution<int> farPriceDistance(10, 100);

  // More small orders, fewer large orders.
  std::lognormal_distribution<double> quantityDistribution(2.0, 0.8);

  uint64_t nextOrderId = 1;

  // ==========================================================
  // Latencies
  // ==========================================================

  std::vector<uint64_t> latencies;
  latencies.reserve(NUM_EVENTS);

  // ==========================================================
  // Event loop
  // ==========================================================

  auto totalStart = std::chrono::steady_clock::now();

  for (uint64_t event = 0; event < NUM_EVENTS; ++event) {

    // --------------------------------------------------------
    // Select instrument
    //
    // Uniform for now. Later this can be replaced with a
    // volume-weighted / liquidity-weighted distribution.
    // --------------------------------------------------------

    const size_t instrumentIndex = instrumentDist(rng);
    InstrumentState &instrument = instruments[instrumentIndex];

    const Instrument instrumentId = instrument.id;

    RestingOrderTracker &bookOrders = restingOrders[instrumentIndex];

    stats.eventsByInstrument[instrumentIndex]++;

    // --------------------------------------------------------
    // Common market factor
    // --------------------------------------------------------

    const double commonShock = marketShock(rng);

    // --------------------------------------------------------
    // Persistent order-flow imbalance
    //
    // Mean-reverting AR(1)-like process.
    // --------------------------------------------------------

    instrument.flowImbalance =
        0.985 * instrument.flowImbalance + flowShock(rng);

    instrument.flowImbalance = std::clamp(instrument.flowImbalance, -1.0, 1.0);

    // --------------------------------------------------------
    // Fair-price evolution
    //
    // Common market movement + instrument-specific movement.
    // --------------------------------------------------------

    const double returnShock = instrument.beta * commonShock + idioShock(rng);

    const double drift =
        0.0005 * (instrument.initialPrice - instrument.fairPrice);

    instrument.fairPrice += drift + instrument.volatility * returnShock;

    instrument.fairPrice = std::max(1.0, instrument.fairPrice);

    // --------------------------------------------------------
    // Activity regime
    // --------------------------------------------------------

    if (instrument.activityRemaining > 0) {

      instrument.activityRemaining--;

    } else {

      if (probability(rng) < 0.0015) {

        instrument.activity = probability(rng) < 0.75 ? 1.5 : 2.5;

        instrument.activityRemaining = 500 + (rng() % 3000);

      } else {

        instrument.activity = 1.0;
      }
    }

    // --------------------------------------------------------
    // Event selection
    // --------------------------------------------------------

    int eventType = eventDist(rng);

    // Flow imbalance changes BUY/SELL pressure rather than
    // simply changing the event category.
    if (instrument.activity > 1.0 && probability(rng) < 0.15) {

      eventType = MARKET_END + static_cast<int>(rng() % 65);
    }

    // --------------------------------------------------------
    // CANCEL
    // --------------------------------------------------------

    if (eventType < CANCEL_END && !bookOrders.empty()) {

      const uint64_t orderId = bookOrders.randomId(rng);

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

        bookOrders.remove(orderId);

        delete order;
      }

      continue;
    }

    // --------------------------------------------------------
    // MODIFY
    // --------------------------------------------------------

    if (eventType < MODIFY_END && !bookOrders.empty()) {

      const uint64_t orderId = bookOrders.randomId(rng);

      double distance = std::abs(nearPriceDistance(rng));

      distance = std::max(distance, 0.5);

      uint64_t newPrice;

      // Positive flow pushes more repricing toward the bid;
      // negative flow toward the ask.
      const bool buyPressure = instrument.flowImbalance > 0.0;

      if (probability(rng) < 0.5) {

        newPrice = static_cast<uint64_t>(
            std::max(1.0, instrument.fairPrice - distance));

      } else {

        newPrice = static_cast<uint64_t>(instrument.fairPrice + distance);
      }

      // Slightly bias modification direction with order flow.
      if (buyPressure && probability(rng) < 0.25) {

        newPrice = static_cast<uint64_t>(instrument.fairPrice + distance);
      }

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

      processTrades(trades, stats, bookOrders);

      if (response.status == OrderStatus::FILLED) {

        stats.filled++;

        Order *order = bookOrders.remove(orderId);

        if (order != nullptr)
          delete order;
      }

      continue;
    }

    // --------------------------------------------------------
    // MARKET ORDER
    // --------------------------------------------------------

    if (eventType < MARKET_END) {

      // Flow imbalance determines taker direction.
      double buyProbability = 0.5 + 0.30 * instrument.flowImbalance;

      buyProbability = std::clamp(buyProbability, 0.10, 0.90);

      Side side = probability(rng) < buyProbability ? Side::BUY : Side::SELL;

      uint64_t quantity = std::max<uint64_t>(
          1, static_cast<uint64_t>(quantityDistribution(rng) *
                                   (instrument.activity > 1.0 ? 1.75 : 1.5)));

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
      stats.ordersByInstrument[instrumentIndex]++;

      processTrades(trades, stats, bookOrders);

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

    // --------------------------------------------------------
    // LIMIT ORDER
    // --------------------------------------------------------

    double buyProbability = 0.5 + 0.25 * instrument.flowImbalance;

    buyProbability = std::clamp(buyProbability, 0.15, 0.85);

    Side side = probability(rng) < buyProbability ? Side::BUY : Side::SELL;

    uint64_t quantity =
        std::max<uint64_t>(1, static_cast<uint64_t>(quantityDistribution(rng)));

    quantity = std::min<uint64_t>(quantity, 1000);

    bool aggressive = eventType < AGGRESSIVE_LIMIT_END;

    double distance;

    // --------------------------------------------------------
    // Price selection
    // --------------------------------------------------------

    if (aggressive) {

      distance = std::abs(nearPriceDistance(rng));

      distance = std::max(distance, 0.5);

    } else {

      if (probability(rng) < 0.90) {

        distance = std::abs(nearPriceDistance(rng));

        distance = std::max(distance, 0.5);

      } else {

        distance = static_cast<double>(farPriceDistance(rng));
      }
    }

    uint64_t price;

    if (aggressive) {

      // Aggressive BUY crosses toward fair value.
      // Aggressive SELL crosses toward fair value.

      if (side == Side::BUY) {

        price = static_cast<uint64_t>(instrument.fairPrice + distance);

      } else {

        price = static_cast<uint64_t>(
            std::max(1.0, instrument.fairPrice - distance));
      }

      stats.aggressiveLimitOrders++;

    } else {

      // Passive liquidity sits away from fair value.

      if (side == Side::BUY) {

        price = static_cast<uint64_t>(
            std::max(1.0, instrument.fairPrice - distance));

      } else {

        price = static_cast<uint64_t>(instrument.fairPrice + distance);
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
    stats.ordersByInstrument[instrumentIndex]++;

    processTrades(trades, stats, bookOrders);

    // --------------------------------------------------------
    // FILLED
    // --------------------------------------------------------

    if (response.status == OrderStatus::FILLED) {

      stats.filled++;

      delete order;

      continue;
    }

    // --------------------------------------------------------
    // PARTIALLY FILLED
    // --------------------------------------------------------

    if (response.status == OrderStatus::PARTIALLY_FILLED) {

      stats.partialFilled++;
      stats.resting++;

      bookOrders.add(order);

      continue;
    }

    // --------------------------------------------------------
    // ACCEPTED / RESTING
    // --------------------------------------------------------

    if (response.status == OrderStatus::ACCEPTED) {

      stats.resting++;

      bookOrders.add(order);

      continue;
    }

    delete order;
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

  BenchmarkResult result = calculateResults(latencies, totalNanoseconds);

  // ==========================================================
  // Results
  // ==========================================================

  std::cout << "\n";
  std::cout << "========================================\n";
  std::cout << "       SIMX MARKET SIMULATION 3         \n";
  std::cout << "========================================\n";

  std::cout << "Events              : " << NUM_EVENTS << "\n";

  std::cout << "Instruments         : " << NUM_INSTRUMENTS << "\n";

  std::cout << "Simulation time     : " << totalSeconds << " sec\n";

  std::cout << "Simulation throughput : " << eventsPerSecond << " events/sec\n";

  printResults(result);

  // ==========================================================
  // Market statistics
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

  std::cout << "Resting orders      : " << stats.resting << "\n";

  // ==========================================================
  // Per-instrument statistics
  // ==========================================================

  std::cout << "\n";
  std::cout << "----------------------------------------\n";
  std::cout << "Instrument Statistics\n";
  std::cout << "----------------------------------------\n";

  for (size_t i = 0; i < NUM_INSTRUMENTS; ++i) {

    const auto &instrument = instruments[i];

    std::cout << instrument.name << " (ID " << instrument.id << ")"
              << " | Fair " << std::fixed << std::setprecision(2)
              << instrument.fairPrice << " | Events "
              << stats.eventsByInstrument[i] << " | Orders "
              << stats.ordersByInstrument[i] << " | Resting "
              << restingOrders[i].size() << "\n";
  }

  std::cout << "========================================\n";

  return 0;
}