#include "simx/simx.hpp"
#include "simx/include/services/partitionConfig.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

// ============================================================
// SIMX MARKET SIMULATION 4
//
// Multi-instrument synthetic market microstructure simulator.
//
// Main differences from SIM3:
//
//   - Simulated event time
//   - Symbol-specific liquidity/activity
//   - Integer tick prices and symbol-specific spreads
//   - Explicit fair value
//   - Explicit spread model
//   - Realistic depth profile
//   - Persistent order-flow imbalance
//   - Age-aware cancellation
//   - Different order arrival rates by instrument
//   - Market-impact / price-pressure behaviour
//   - Correlated market factor
//   - Instrument-specific idiosyncratic factor
//
// This is still a synthetic model.
// It is intended to generate plausible market microstructure,
// not reproduce a specific exchange tick-for-tick.
// ============================================================

using Instrument = uint16_t;

// ============================================================
// Configuration
// ============================================================

constexpr uint64_t NUM_EVENTS = 10'000'000;
constexpr size_t EXPECTED_LIVE_ORDERS = NUM_EVENTS / 2;

constexpr size_t NUM_INSTRUMENTS = 8;

constexpr double INITIAL_TIME_US = 0.0;

// ============================================================
// Instrument configuration
// ============================================================

struct InstrumentConfig {

  Instrument id;
  const char *name;

  // Typical spread in ticks.
  double spreadTicks;

  // Volatility per simulated event.
  double volatility;

  // Relative activity.
  double activityWeight;

  // Exposure to common market factor.
  double beta;

  // Typical order size.
  double meanOrderSize;

  // Number of depth levels used by passive orders.
  uint32_t depthLevels;

  // Base cancellation probability.
  double cancelRate;

  // Modify probability.
  double modifyRate;

  // Market-order probability.
  double marketRate;
};

static constexpr std::array<InstrumentConfig, NUM_INSTRUMENTS> INSTRUMENTS = {{
    {
        0,
        "ALPHA",
        1.0,
        0.020,
        1.00,
        1.00,
        100.0,
        10,
        0.025,
        0.050,
        0.100,
    },
    {
        1,
        "BETA",
        1.0,
        0.030,
        0.80,
        1.10,
        150.0,
        12,
        0.020,
        0.040,
        0.090,
    },
    {
        2,
        "GAMMA",
        1.5,
        0.015,
        0.60,
        0.80,
        80.0,
        14,
        0.030,
        0.055,
        0.080,
    },
    {
        3,
        "DELTA",
        1.0,
        0.040,
        0.55,
        1.30,
        200.0,
        10,
        0.018,
        0.035,
        0.120,
    },
    {
        4,
        "EPSILON",
        2.0,
        0.012,
        0.45,
        0.70,
        60.0,
        16,
        0.035,
        0.060,
        0.070,
    },
    {
        5,
        "ZETA",
        1.0,
        0.025,
        0.70,
        1.00,
        120.0,
        12,
        0.022,
        0.045,
        0.100,
    },
    {
        6,
        "ETA",
        1.5,
        0.050,
        0.35,
        1.40,
        250.0,
        10,
        0.015,
        0.030,
        0.130,
    },
    {
        7,
        "THETA",
        1.5,
        0.018,
        0.50,
        0.90,
        75.0,
        14,
        0.028,
        0.050,
        0.085,
    },
}};

// ============================================================
// Market state
// ============================================================

struct InstrumentState {

  // The simulator moves in compact tick slots. Orders carry slot * tickSize.
  std::uint64_t tickSize;
  std::int64_t minSlot;
  std::int64_t maxSlot;
  std::int64_t openingSlot;
  std::int64_t fairSlot;
  std::int64_t subTickRemainder;
  std::int64_t bidSlot;
  std::int64_t askSlot;

  // Persistent order-flow imbalance.
  //
  // [-1, +1]
  //
  // positive -> BUY pressure
  // negative -> SELL pressure
  double orderFlow;

  // Volatility regime.
  double volatilityMultiplier;

  // Remaining duration of current regime.
  uint64_t regimeRemaining;

  // Simulated event time for this instrument.
  double simulatedTimeUs;

  // Number of events assigned to this instrument.
  uint64_t events = 0;
};

// ============================================================
// Statistics
// ============================================================

struct MarketStats {

  uint64_t events = 0;

  uint64_t orders = 0;

  uint64_t limitOrders = 0;

  uint64_t passiveLimits = 0;

  uint64_t aggressiveLimits = 0;

  uint64_t marketOrders = 0;

  uint64_t cancels = 0;

  uint64_t modifies = 0;

  uint64_t trades = 0;

  uint64_t tradedQuantity = 0;

  uint64_t filledOrders = 0;

  uint64_t partialFills = 0;

  uint64_t cancelledOrders = 0;

  uint64_t restingOrders = 0;

  std::array<uint64_t, NUM_INSTRUMENTS> eventsByInstrument{};

  std::array<uint64_t, NUM_INSTRUMENTS> ordersByInstrument{};

  std::array<uint64_t, NUM_INSTRUMENTS> tradesByInstrument{};
};

// ============================================================
// Latency results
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
// Resting order tracker
//
// Used by the simulator only.
//
// MatchingEngine owns the actual book.
// This structure lets the simulator select active orders
// efficiently for cancellation/modification.
// ============================================================

struct TrackedOrder {

  uint64_t orderId;
  Instrument instrument;
  uint64_t createdTimeUs;
  Side side;
  Order *order;
};

struct RestingOrderTracker {

  std::vector<uint64_t> ids;
  std::unordered_map<uint64_t, size_t> index;
  std::unordered_map<uint64_t, TrackedOrder> metadata;

  void reserve(size_t n) {
    ids.reserve(n);
    index.reserve(n);
    metadata.reserve(n);
  }

  bool empty() const { return ids.empty(); }
  size_t size() const { return ids.size(); }

  uint64_t randomId(std::mt19937_64 &rng) const {
    std::uniform_int_distribution<size_t> dist(0, ids.size() - 1);
    return ids[dist(rng)];
  }

  const TrackedOrder *get(uint64_t orderId) const {
    auto it = metadata.find(orderId);
    if (it == metadata.end())
      return nullptr;
    return &it->second;
  }

  void add(Order *order, Instrument instrument, uint64_t createdTimeUs,
           Side side) {
    const uint64_t orderId = order->orderId;
    index[orderId] = ids.size();
    ids.push_back(orderId);
    metadata.emplace(
        orderId, TrackedOrder{orderId, instrument, createdTimeUs, side, order});
  }

  Order *remove(uint64_t orderId) {
    auto it = index.find(orderId);
    if (it == index.end())
      return nullptr;

    auto meta = metadata.find(orderId);
    Order *order = (meta == metadata.end()) ? nullptr : meta->second.order;

    size_t removeIndex = it->second;
    uint64_t lastId = ids.back();

    ids[removeIndex] = lastId;
    index[lastId] = removeIndex;
    ids.pop_back();
    index.erase(orderId);
    metadata.erase(orderId);

    return order;
  }
};

// ============================================================
// Percentile
// ============================================================

static uint64_t percentile(std::vector<uint64_t> &latencies, double p) {

  const size_t index =
      static_cast<size_t>(p * static_cast<double>(latencies.size() - 1));

  return latencies[index];
}

// ============================================================
// Benchmark calculation
// ============================================================

static BenchmarkResult calculateResults(std::vector<uint64_t> &latencies,
                                        uint64_t totalNanoseconds) {

  std::sort(latencies.begin(), latencies.end());

  double totalSeconds = static_cast<double>(totalNanoseconds) / 1'000'000'000.0;

  double average = 0.0;

  for (uint64_t latency : latencies) {

    average += static_cast<double>(latency);
  }

  average /= static_cast<double>(latencies.size());

  double eventsPerSecond = static_cast<double>(latencies.size()) / totalSeconds;

  return {latencies.front(),
          percentile(latencies, 0.50),
          percentile(latencies, 0.90),
          percentile(latencies, 0.95),
          percentile(latencies, 0.99),
          percentile(latencies, 0.999),
          latencies.back(),
          average,
          totalSeconds,
          eventsPerSecond};
}

// ============================================================
// Price helpers
// ============================================================

constexpr std::int64_t subTicksPerTick = 1'000'000;

static std::int64_t clampSlot(const InstrumentState &state, std::int64_t slot) {
  return std::clamp(slot, state.minSlot, state.maxSlot);
}

static void moveFairPrice(InstrumentState &state, double movement) {
  // Carry fractional shocks so repeated sub-tick moves can change the price.
  const auto subTicks =
      state.subTickRemainder + std::llround(movement * subTicksPerTick);
  state.fairSlot = clampSlot(state, state.fairSlot + subTicks / subTicksPerTick);
  state.subTickRemainder = subTicks % subTicksPerTick;
  if ((state.fairSlot == state.minSlot && state.subTickRemainder < 0) ||
      (state.fairSlot == state.maxSlot && state.subTickRemainder > 0)) {
    state.subTickRemainder = 0;
  }
}

static void setQuote(InstrumentState &state, double spreadTicks) {
  const auto spread =
      static_cast<std::int64_t>(std::llround(std::max(1.0, spreadTicks)));
  state.bidSlot = std::min(state.maxSlot - 1, clampSlot(state, state.fairSlot - spread / 2));
  state.askSlot =
      std::max(state.bidSlot + 1, clampSlot(state, state.fairSlot + (spread + 1) / 2));
}

// ============================================================
// Update instrument state
// ============================================================

static void
updateMarketState(InstrumentState &state, const InstrumentConfig &config,
                  double commonShock, std::mt19937_64 &rng,
                  std::normal_distribution<double> &idioShock,
                  std::normal_distribution<double> &flowShock,
                  std::uniform_real_distribution<double> &probability) {

  // ----------------------------------------------------------
  // Volatility regime
  // ----------------------------------------------------------

  if (state.regimeRemaining > 0) {

    --state.regimeRemaining;

  } else {

    double regimeRoll = probability(rng);

    if (regimeRoll < 0.003) {

      // High-volatility regime.

      state.volatilityMultiplier = 2.5;

      state.regimeRemaining = 500 + (rng() % 5000);

    } else if (regimeRoll < 0.01) {

      // Low-volatility regime.

      state.volatilityMultiplier = 0.55;

      state.regimeRemaining = 500 + (rng() % 5000);

    } else {

      state.volatilityMultiplier = 1.0;

      state.regimeRemaining = 1000 + (rng() % 5000);
    }
  }

  // ----------------------------------------------------------
  // Persistent order flow
  //
  // AR(1)-like process.
  // ----------------------------------------------------------

  state.orderFlow = 0.985 * state.orderFlow + flowShock(rng);

  state.orderFlow = std::clamp(state.orderFlow, -1.0, 1.0);

  // ----------------------------------------------------------
  // Price movement
  // ----------------------------------------------------------

  double shock = config.beta * commonShock + idioShock(rng);

  double meanReversion = 0.0005 * (state.openingSlot - state.fairSlot);

  moveFairPrice(state, meanReversion + config.volatility * state.volatilityMultiplier * shock);

  // ----------------------------------------------------------
  // Explicit spread
  //
  // Spread widens during high volatility and strong imbalance.
  // ----------------------------------------------------------

  double imbalance = std::abs(state.orderFlow);

  double spreadTicks =
      config.spreadTicks *
      (1.0 + 0.5 * (state.volatilityMultiplier - 1.0) + 0.35 * imbalance);

  setQuote(state, spreadTicks);
}

// ============================================================
// Select event type
// ============================================================

enum class EventType {

  CANCEL,

  MODIFY,

  MARKET,

  LIMIT
};

static EventType
selectEventType(const InstrumentConfig &config, const InstrumentState &state,
                bool hasRestingOrders, std::mt19937_64 &rng,
                std::uniform_real_distribution<double> &probability) {

  double cancelRate = config.cancelRate;

  double modifyRate = config.modifyRate;

  double marketRate = config.marketRate;

  // More cancellation during volatility.
  cancelRate *= state.volatilityMultiplier;

  // More market taking when order flow is strong.
  marketRate *= (1.0 + 0.8 * std::abs(state.orderFlow));

  // Modify activity increases slightly
  // during active periods.
  modifyRate *= (1.0 + 0.4 * (state.volatilityMultiplier - 1.0));

  double total = cancelRate + modifyRate + marketRate;

  double roll = probability(rng);

  if (hasRestingOrders && roll < cancelRate) {

    return EventType::CANCEL;
  }

  if (roll < cancelRate + modifyRate) {

    return EventType::MODIFY;
  }

  if (roll < total) {

    return EventType::MARKET;
  }

  return EventType::LIMIT;
}

// ============================================================
// Choose side
// ============================================================

static Side chooseSide(double orderFlow, std::mt19937_64 &rng,
                       std::uniform_real_distribution<double> &probability) {

  double buyProbability = 0.5 + 0.30 * orderFlow;

  buyProbability = std::clamp(buyProbability, 0.05, 0.95);

  return probability(rng) < buyProbability ? Side::BUY : Side::SELL;
}

// ============================================================
// Generate passive price
//
// Depth follows approximately exponential decay:
//
// level 1 -> most liquidity
// level 2 -> less
// level 3 -> less
// ...
// ============================================================

static std::int64_t generatePassiveSlot(const InstrumentConfig &config,
                                         const InstrumentState &state, Side side,
                                         std::mt19937_64 &rng) {

  std::uniform_int_distribution<int> depthDistribution(
      1, static_cast<int>(config.depthLevels));

  int level = depthDistribution(rng);

  double depth = static_cast<double>(level);

  // Exponential-like depth spacing.
  double distanceTicks = 0.75 * depth + 0.15 * depth * depth;

  // Strong order flow pushes passive
  // liquidity slightly away from the
  // pressured side.
  if (side == Side::BUY && state.orderFlow > 0.0) {

    distanceTicks *= 1.0 + 0.35 * state.orderFlow;

  } else if (side == Side::SELL && state.orderFlow < 0.0) {

    distanceTicks *= 1.0 + 0.35 * std::abs(state.orderFlow);
  }

  const auto distance = std::llround(distanceTicks);
  return clampSlot(state, side == Side::BUY ? state.bidSlot - distance
                                      : state.askSlot + distance);
}

// ============================================================
// Generate aggressive limit price
// ============================================================

static std::int64_t generateAggressiveSlot(
    const InstrumentState &state, Side side, std::mt19937_64 &rng,
    std::uniform_real_distribution<double> &probability) {
  const std::int64_t ticks = probability(rng) < 0.85 ? 1 : 2 + rng() % 3;
  return clampSlot(state, side == Side::BUY ? state.askSlot + ticks : state.bidSlot - ticks);
}

// ============================================================
// Quantity generation
// ============================================================

static uint64_t
generateQuantity(const InstrumentConfig &config, double activityMultiplier,
                 std::lognormal_distribution<double> &quantityDistribution,
                 std::mt19937_64 &rng) {

  double quantity =
      config.meanOrderSize * quantityDistribution(rng) / std::exp(2.0);

  quantity *= activityMultiplier;

  quantity = std::max(quantity, 1.0);

  quantity = std::min(quantity, config.meanOrderSize * 20.0);

  return static_cast<uint64_t>(quantity);
}

// ============================================================
// Trade processing
// ============================================================

static void processTrades(const std::vector<Trade> &trades, MarketStats &stats,
                          RestingOrderTracker &tracker,
                          Instrument instrumentId) {

  for (const Trade &trade : trades) {
    stats.trades++;
    stats.tradedQuantity += trade.quantity;
    stats.tradesByInstrument[instrumentId]++;

    // A trade can completely consume a resting order.
    // The matching engine has already removed it from the book and
    // decremented remQuantity. The simulator tracker owns the lifetime
    // of the Order* it originally created.
    const TrackedOrder *buy = tracker.get(trade.buyOrderId);
    if (buy != nullptr && buy->order != nullptr &&
        buy->order->remQuantity == 0) {
      Order *order = tracker.remove(trade.buyOrderId);
      if (order != nullptr) {
        delete order;
        stats.filledOrders++;
      }
    }

    const TrackedOrder *sell = tracker.get(trade.sellOrderId);
    if (sell != nullptr && sell->order != nullptr &&
        sell->order->remQuantity == 0) {
      Order *order = tracker.remove(trade.sellOrderId);
      if (order != nullptr) {
        delete order;
        stats.filledOrders++;
      }
    }
  }
}

// ============================================================
// Print benchmark
// ============================================================

static void printBenchmark(const BenchmarkResult &result) {

  std::cout << "\n"
            << "----------------------------------------\n"
            << "Latency\n"
            << "----------------------------------------\n";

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
// MAIN
// ============================================================

static std::string currentTradingDate() {
  const auto now = std::time(nullptr);
  std::ostringstream date;
  date << std::put_time(std::localtime(&now), "%Y%m%d");
  return date.str();
}

int main(int argc, char **argv) try {
  if (argc > 4) {
    std::cerr << "Usage: " << argv[0] << " [YYYYMMDD] [ltp-directory] [tick-sizes]\n";
    return 1;
  }
  const auto tradingDate = argc >= 2 ? std::string(argv[1]) : currentTradingDate();
  const std::filesystem::path ltpDirectory = argc >= 3 ? argv[2] : "data/ltp";
  std::filesystem::create_directories(ltpDirectory);
  MatchingEngine engine(ltpDirectory);
  std::vector<Trade> trades;
  trades.reserve(64);

  const auto tickSizes = argc == 4
                             ? simx::parseIds<std::uint64_t>(argv[3], 1, MAX_PRICE)
                             : std::vector<std::uint64_t>(NUM_INSTRUMENTS, 1);
  if (tickSizes.size() != NUM_INSTRUMENTS) {
    throw std::invalid_argument("Provide one unsigned tick size per simulated instrument");
  }

  std::vector<Instrument> activeInstruments;
  activeInstruments.reserve(INSTRUMENTS.size());
  for (std::size_t i = 0; i < INSTRUMENTS.size(); ++i) {
    const auto instrument = INSTRUMENTS[i].id;
    engine.setTickSize(instrument, tickSizes[i]);
    activeInstruments.push_back(instrument);
  }
  engine.warmUp(activeInstruments, EXPECTED_LIVE_ORDERS);

  MarketStats stats;
  std::array<InstrumentState, NUM_INSTRUMENTS> states{};

  // ----------------------------------------------------------
  // Initialize states
  // ----------------------------------------------------------

  for (size_t i = 0; i < NUM_INSTRUMENTS; ++i) {

    const auto &config = INSTRUMENTS[i];

    auto &state = states[i];
    state.tickSize = tickSizes[i];
    state.maxSlot = static_cast<std::int64_t>(MAX_PRICE / state.tickSize);
    // A grid with a single positive slot uses zero for the other side of a quote.
    state.minSlot = std::min(std::int64_t{1}, state.maxSlot - 1);
    state.openingSlot = static_cast<std::int64_t>(engine.lastTradedPrice(config.id) / state.tickSize);
    state.fairSlot = clampSlot(state, state.openingSlot);
    setQuote(state, config.spreadTicks);

    states[i].orderFlow = 0.0;

    states[i].volatilityMultiplier = 1.0;

    states[i].regimeRemaining = 1000;

    states[i].simulatedTimeUs = INITIAL_TIME_US;
  }

  // ----------------------------------------------------------
  // Resting-order trackers
  // ----------------------------------------------------------

  std::array<RestingOrderTracker, NUM_INSTRUMENTS> trackers;

  for (auto &tracker : trackers) {

    tracker.reserve(EXPECTED_LIVE_ORDERS / NUM_INSTRUMENTS);
  }

  // ----------------------------------------------------------
  // RNG
  // ----------------------------------------------------------

  std::mt19937_64 rng(42);

  std::uniform_real_distribution<double> probability(0.0, 1.0);

  std::normal_distribution<double> commonShock(0.0, 1.0);

  std::normal_distribution<double> idioShock(0.0, 1.0);

  std::normal_distribution<double> flowShock(0.0, 0.08);

  std::lognormal_distribution<double> quantityDistribution(2.0, 0.65);

  // Weighted instrument selection.
  std::array<double, NUM_INSTRUMENTS> cumulativeWeights{};

  double totalWeight = 0.0;

  for (size_t i = 0; i < NUM_INSTRUMENTS; ++i) {

    totalWeight += INSTRUMENTS[i].activityWeight;

    cumulativeWeights[i] = totalWeight;
  }

  // ----------------------------------------------------------
  // Order ID
  // ----------------------------------------------------------

  uint64_t nextOrderId = 1;

  // ----------------------------------------------------------
  // Latencies
  // ----------------------------------------------------------

  std::vector<uint64_t> latencies;

  latencies.reserve(NUM_EVENTS);

  // ----------------------------------------------------------
  // Simulation clock
  //
  // We don't sleep in real time.
  //
  // This is simulated time only.
  // ----------------------------------------------------------

  double globalTimeUs = INITIAL_TIME_US;

  // ----------------------------------------------------------
  // Benchmark start
  // ----------------------------------------------------------

  auto totalStart = std::chrono::steady_clock::now();

  // ==========================================================
  // EVENT LOOP
  // ==========================================================

  for (uint64_t event = 0; event < NUM_EVENTS; ++event) {

    // --------------------------------------------------------
    // Select instrument according to
    // activity/liquidity weights.
    // --------------------------------------------------------

    double roll = probability(rng) * totalWeight;

    size_t instrumentIndex = 0;

    while (instrumentIndex < NUM_INSTRUMENTS - 1 &&
           roll > cumulativeWeights[instrumentIndex]) {

      ++instrumentIndex;
    }

    const auto &config = INSTRUMENTS[instrumentIndex];

    auto &state = states[instrumentIndex];

    auto &tracker = trackers[instrumentIndex];

    const Instrument instrumentId = config.id;

    state.events++;

    stats.events++;

    stats.eventsByInstrument[instrumentIndex]++;

    // --------------------------------------------------------
    // Simulated event arrival time.
    //
    // High activity instruments have
    // smaller inter-arrival times.
    // --------------------------------------------------------

    double baseInterArrivalUs = 1.0 / std::max(config.activityWeight, 0.05);

    double activityMultiplier = state.volatilityMultiplier;

    double arrivalNoise = 0.5 + probability(rng);

    double deltaTimeUs = baseInterArrivalUs * arrivalNoise / activityMultiplier;

    globalTimeUs += deltaTimeUs;

    state.simulatedTimeUs = globalTimeUs;

    // --------------------------------------------------------
    // Common market factor
    //
    // This creates correlation between
    // instruments.
    // --------------------------------------------------------

    double common = commonShock(rng);

    updateMarketState(state, config, common, rng, idioShock, flowShock,
                      probability);

    // --------------------------------------------------------
    // Event type
    // --------------------------------------------------------

    EventType eventType =
        selectEventType(config, state, !tracker.empty(), rng, probability);

    // ========================================================
    // CANCEL
    // ========================================================

    if (eventType == EventType::CANCEL) {

      if (tracker.empty()) {

        // No active order.
        // Generate a limit order instead.
        eventType = EventType::LIMIT;

      } else {

        // ----------------------------------------------------
        // Age-aware cancellation
        //
        // Older orders are more likely to
        // disappear.
        // ----------------------------------------------------

        uint64_t selectedId = tracker.randomId(rng);

        const TrackedOrder *metadata = tracker.get(selectedId);

        if (metadata == nullptr)
          continue;

        double ageUs = std::max(
            0.0, globalTimeUs - static_cast<double>(metadata->createdTimeUs));

        double ageFactor = 1.0 + std::min(ageUs / 1000.0, 4.0);

        double cancelProbability = config.cancelRate * ageFactor;

        // If the selected order is not
        // old enough, occasionally choose
        // another random order.
        if (probability(rng) > std::min(cancelProbability * 20.0, 1.0)) {

          continue;
        }

        auto start = std::chrono::steady_clock::now();

        auto [response, order] = engine.cancel(instrumentId, selectedId);

        auto end = std::chrono::steady_clock::now();

        latencies.push_back(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
                .count());

        stats.cancels++;

        if (response.status == OrderStatus::CANCELLED) {

          stats.cancelledOrders++;

          tracker.remove(selectedId);
          delete order;

        } else if (response.status == OrderStatus::REJECTED) {
        }

        continue;
      }
    }

    // ========================================================
    // MODIFY
    // ========================================================

    if (eventType == EventType::MODIFY) {

      if (tracker.empty()) {

        eventType = EventType::LIMIT;

      } else {

        uint64_t selectedId = tracker.randomId(rng);

        const TrackedOrder *metadata = tracker.get(selectedId);

        if (metadata == nullptr)
          continue;

        // ----------------------------------------------------
        // Price modification.
        //
        // Usually stays relatively close
        // to current fair value.
        // ----------------------------------------------------

        const std::int64_t distanceTicks =
            1 + rng() % std::max(std::uint32_t{1}, config.depthLevels / 2);
        const auto newSlot = clampSlot(state, metadata->side == Side::BUY
                                             ? state.bidSlot - distanceTicks
                                             : state.askSlot + distanceTicks);

        uint64_t newQuantity = generateQuantity(
            config, state.volatilityMultiplier, quantityDistribution, rng);

        auto start = std::chrono::steady_clock::now();

        const auto response = engine.modify(
            instrumentId, selectedId,
            static_cast<uint64_t>(newSlot) * state.tickSize, newQuantity, trades);

        auto end = std::chrono::steady_clock::now();

        latencies.push_back(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
                .count());

        stats.modifies++;

        processTrades(trades, stats, tracker, instrumentId);

        if (response.status == OrderStatus::FILLED) {
          // processTrades() removes and deletes fully consumed resting orders.
        } else if (response.status == OrderStatus::REJECTED) {
          // Rejected modify leaves the existing resting order intact.
        }

        continue;
      }
    }

    // ========================================================
    // MARKET ORDER
    // ========================================================

    if (eventType == EventType::MARKET) {

      Side side = chooseSide(state.orderFlow, rng, probability);

      uint64_t quantity = generateQuantity(
          config, state.volatilityMultiplier * 1.5, quantityDistribution, rng);

      uint64_t orderId = nextOrderId++;

      Order *order =
          new Order(orderId, side, OrderType::MARKET, 0, quantity, event);

      auto start = std::chrono::steady_clock::now();

      const auto response = engine.execute(instrumentId, order, trades);

      auto end = std::chrono::steady_clock::now();

      latencies.push_back(
          std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
              .count());

      stats.orders++;

      stats.marketOrders++;

      stats.ordersByInstrument[instrumentIndex]++;

      processTrades(trades, stats, tracker, instrumentId);

      if (response.status == OrderStatus::FILLED) {

        stats.filledOrders++;

      } else if (response.status == OrderStatus::PARTIALLY_FILLED) {

        stats.partialFills++;
      }

      delete order;

      continue;
    }

    // ========================================================
    // LIMIT ORDER
    // ========================================================

    Side side = chooseSide(state.orderFlow, rng, probability);

    // --------------------------------------------------------
    // Passive vs aggressive.
    //
    // Most limit orders should provide
    // liquidity.
    // --------------------------------------------------------

    bool aggressive = probability(rng) < 0.12;

    uint64_t quantity = generateQuantity(config, state.volatilityMultiplier,
                                         quantityDistribution, rng);

    std::int64_t slot;

    if (aggressive) {

      slot = generateAggressiveSlot(state, side, rng, probability);

      stats.aggressiveLimits++;

    } else {

      slot = generatePassiveSlot(config, state, side, rng);

      stats.passiveLimits++;
    }

    uint64_t orderId = nextOrderId++;

    const auto price = static_cast<uint64_t>(slot) * state.tickSize;
    Order *order = new Order(orderId, side, OrderType::LIMIT, price, quantity, event);

    auto start = std::chrono::steady_clock::now();

    const auto response = engine.execute(instrumentId, order, trades);

    auto end = std::chrono::steady_clock::now();

    latencies.push_back(
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
            .count());

    stats.orders++;

    stats.limitOrders++;

    stats.ordersByInstrument[instrumentIndex]++;

    processTrades(trades, stats, tracker, instrumentId);

    // --------------------------------------------------------
    // Fully filled
    // --------------------------------------------------------

    if (response.status == OrderStatus::FILLED) {

      stats.filledOrders++;

      delete order;

      continue;
    }

    // --------------------------------------------------------
    // Partially filled / resting
    // --------------------------------------------------------

    if (response.status == OrderStatus::PARTIALLY_FILLED ||
        response.status == OrderStatus::ACCEPTED) {

      stats.restingOrders++;

      tracker.add(order, instrumentId, static_cast<uint64_t>(globalTimeUs),
                  side);

      continue;
    }

    delete order;
  }

  // ==========================================================
  // END
  // ==========================================================

  auto totalEnd = std::chrono::steady_clock::now();
  const auto snapshot = engine.saveClosingPrices(ltpDirectory, tradingDate);

  uint64_t totalNanoseconds =
      std::chrono::duration_cast<std::chrono::nanoseconds>(totalEnd -
                                                           totalStart)
          .count();

  double totalSeconds = static_cast<double>(totalNanoseconds) / 1'000'000'000.0;

  double eventsPerSecond = static_cast<double>(NUM_EVENTS) / totalSeconds;

  BenchmarkResult result = calculateResults(latencies, totalNanoseconds);

  // ==========================================================
  // RESULTS
  // ==========================================================

  std::cout << "\n"
            << "========================================\n"
            << "       SIMX MARKET SIMULATION 4         \n"
            << "========================================\n";

  std::cout << "Events              : " << NUM_EVENTS << "\n";

  std::cout << "Instruments         : " << NUM_INSTRUMENTS << "\n";

  std::cout << "Simulation time     : " << totalSeconds << " sec\n";

  std::cout << "Simulation throughput : " << eventsPerSecond << " events/sec\n";

  printBenchmark(result);

  // ==========================================================
  // Market statistics
  // ==========================================================

  std::cout << "\n"
            << "----------------------------------------\n"
            << "Market Statistics\n"
            << "----------------------------------------\n";

  std::cout << "Orders              : " << stats.orders << "\n";

  std::cout << "Limit orders        : " << stats.limitOrders << "\n";

  std::cout << "  Passive limits    : " << stats.passiveLimits << "\n";

  std::cout << "  Aggressive limits : " << stats.aggressiveLimits << "\n";

  std::cout << "Market orders       : " << stats.marketOrders << "\n";

  std::cout << "Cancels             : " << stats.cancels << "\n";

  std::cout << "Modifies            : " << stats.modifies << "\n";

  std::cout << "\n";

  std::cout << "Trades              : " << stats.trades << "\n";

  std::cout << "Traded quantity     : " << stats.tradedQuantity << "\n";

  std::cout << "Filled orders       : " << stats.filledOrders << "\n";

  std::cout << "Partial fills       : " << stats.partialFills << "\n";

  std::cout << "Cancelled orders    : " << stats.cancelledOrders << "\n";

  std::cout << "Resting orders      : " << stats.restingOrders << "\n";

  // ==========================================================
  // Instrument statistics
  // ==========================================================

  std::cout << "\n"
            << "----------------------------------------\n"
            << "Instrument Statistics\n"
            << "----------------------------------------\n";

  for (size_t i = 0; i < NUM_INSTRUMENTS; ++i) {

    const auto &config = INSTRUMENTS[i];

    const auto &state = states[i];

    std::cout << config.name << " (ID " << config.id << ")"
              << " | Open " << state.openingSlot * state.tickSize
              << " | LTP " << engine.lastTradedPrice(config.id)
              << " | Fair " << state.fairSlot * state.tickSize
              << " | Bid " << state.bidSlot * state.tickSize << " | Ask "
              << state.askSlot * state.tickSize << " | Events " << state.events << " | Orders "
              << stats.ordersByInstrument[i] << " | Resting "
              << trackers[i].size() << "\n";
  }

  std::cout << "========================================\n";

  std::cout << "Closing LTP snapshot " << snapshot << '\n';
  return 0;
} catch (const std::exception &error) {
  std::cerr << "SIMX session failed: " << error.what() << '\n';
  return 1;
}
