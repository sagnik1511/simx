#include "simx/simx.hpp"

#include <cstdint>
#include <iomanip>
#include <iostream>
#include <random>
#include <string>
#include <vector>

struct MarketStats {
  uint64_t orders = 0;
  uint64_t limitOrders = 0;
  uint64_t marketOrders = 0;
  uint64_t cancels = 0;
  uint64_t modifies = 0;

  uint64_t trades = 0;
  uint64_t tradedQuantity = 0;

  uint64_t filled = 0;
  uint64_t partialFilled = 0;
  uint64_t resting = 0;
  uint64_t cancelled = 0;
};

static void recordTrades(const std::vector<Trade> &trades, MarketStats &stats) {

  for (const Trade &trade : trades) {
    stats.trades++;
    stats.tradedQuantity += trade.quantity;
  }
}

static const char *statusToString(OrderStatus status) {

  switch (status) {

  case OrderStatus::ACCEPTED:
    return "ACCEPTED";

  case OrderStatus::FILLED:
    return "FILLED";

  case OrderStatus::PARTIALLY_FILLED:
    return "PARTIALLY_FILLED";

  case OrderStatus::CANCELLED:
    return "CANCELLED";

  case OrderStatus::MODIFIED:
    return "MODIFIED";

  case OrderStatus::REJECTED:
    return "REJECTED";
  }

  return "UNKNOWN";
}

int main() {

  constexpr uint64_t NUM_EVENTS = 100'000;

  constexpr Instrument symbol = 0;

  MatchingEngine engine;
  std::vector<Trade> trades;
  trades.reserve(64);

  MarketStats stats;

  /*
   * --------------------------------------------------------
   * Random number generation
   * --------------------------------------------------------
   */

  std::mt19937_64 rng(42);

  /*
   * Starting market price.
   *
   * You are using uint64_t prices currently.
   */

  uint64_t midPrice = 100;

  /*
   * Keep track of currently resting order IDs.
   *
   * We use this for cancel/modify events.
   */

  std::vector<uint64_t> restingOrders;

  restingOrders.reserve(NUM_EVENTS);

  uint64_t nextOrderId = 1;

  /*
   * Event probabilities.
   *
   * These don't need to represent a real exchange exactly.
   * They just create a reasonable synthetic workload.
   */

  std::uniform_int_distribution<int> eventDist(0, 99);

  std::uniform_int_distribution<int> quantityDist(1, 100);

  std::uniform_int_distribution<int> priceOffsetDist(1, 5);

  /*
   * --------------------------------------------------------
   * Simulation
   * --------------------------------------------------------
   */

  for (uint64_t event = 0; event < NUM_EVENTS; ++event) {

    int eventType = eventDist(rng);

    /*
     * ======================================================
     * CANCEL
     * ======================================================
     *
     * 10% probability
     */

    if (eventType < 10 && !restingOrders.empty()) {

      std::uniform_int_distribution<size_t> indexDist(0,
                                                      restingOrders.size() - 1);

      size_t index = indexDist(rng);

      uint64_t orderId = restingOrders[index];

      auto [response, order] = engine.cancel(symbol, orderId);

      if (response.status == OrderStatus::CANCELLED) {

        stats.cancels++;
        stats.cancelled++;

        /*
         * Remove ID from our local list.
         */

        restingOrders[index] = restingOrders.back();
        restingOrders.pop_back();
      }

      /*
       * The cancel() API returns the Order*.
       *
       * The engine no longer owns the active book reference.
       */

      delete order;

      continue;
    }

    /*
     * ======================================================
     * MODIFY
     * ======================================================
     *
     * 10% probability
     */

    if (eventType < 20 && !restingOrders.empty()) {

      std::uniform_int_distribution<size_t> indexDist(0,
                                                      restingOrders.size() - 1);

      size_t index = indexDist(rng);

      uint64_t orderId = restingOrders[index];

      /*
       * Generate a new price around the current market.
       */

      uint64_t newPrice = midPrice + priceOffsetDist(rng);

      /*
       * Randomly choose BUY/SELL side from the
       * existing order is not possible from the
       * current API, so for this simple simulator
       * we modify to a nearby price.
       *
       * Keep quantity = 1 initially to match the
       * current benchmark assumptions.
       */

      const auto response = engine.modify(symbol, orderId, newPrice, 1, trades);

      stats.modifies++;

      recordTrades(trades, stats);

      /*
       * If the order was fully matched, it is no longer
       * resting.
       */

      if (response.status == OrderStatus::FILLED) {

        restingOrders[index] = restingOrders.back();
        restingOrders.pop_back();
      }

      continue;
    }

    /*
     * ======================================================
     * MARKET ORDER
     * ======================================================
     *
     * 15% probability
     */

    if (eventType < 35) {

      Side side = (eventDist(rng) < 50) ? Side::BUY : Side::SELL;

      uint64_t quantity = quantityDist(rng);

      Order *order =
          new Order(nextOrderId++, side, OrderType::MARKET, 0, quantity, event);

      const auto response = engine.execute(symbol, order, trades);

      stats.orders++;
      stats.marketOrders++;

      recordTrades(trades, stats);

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

    /*
     * ======================================================
     * LIMIT ORDER
     * ======================================================
     *
     * Remaining 65%
     */

    Side side = (eventDist(rng) < 50) ? Side::BUY : Side::SELL;

    uint64_t quantity = quantityDist(rng);

    uint64_t offset = priceOffsetDist(rng);

    uint64_t price;

    /*
     * Generate orders around the mid price.
     *
     * BUY:
     *   95 - 99
     *
     * SELL:
     *   101 - 105
     */

    if (side == Side::BUY) {

      price = midPrice - offset;

    } else {

      price = midPrice + offset;
    }

    Order *order = new Order(nextOrderId++, side, OrderType::LIMIT, price,
                             quantity, event);

    const auto response = engine.execute(symbol, order, trades);

    stats.orders++;
    stats.limitOrders++;

    recordTrades(trades, stats);

    /*
     * If the order still has quantity, it is resting.
     */

    if (response.status == OrderStatus::ACCEPTED ||
        response.status == OrderStatus::PARTIALLY_FILLED) {

      restingOrders.push_back(order->orderId);
      stats.resting++;
    }

    if (response.status == OrderStatus::FILLED) {
      stats.filled++;
    } else if (response.status == OrderStatus::PARTIALLY_FILLED) {
      stats.partialFilled++;
    }

    /*
     * IMPORTANT:
     *
     * Do NOT delete a resting order here.
     *
     * The matching engine's order book still contains
     * the pointer.
     */

    if (response.status == OrderStatus::FILLED) {
      delete order;
    }
  }

  /*
   * --------------------------------------------------------
   * Results
   * --------------------------------------------------------
   */

  std::cout << "\n";
  std::cout << "========================================\n";
  std::cout << "       SIMX MARKET SIMULATION           \n";
  std::cout << "========================================\n";

  std::cout << "Events              : " << NUM_EVENTS << "\n";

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

  /*
   * --------------------------------------------------------
   * Final book
   * --------------------------------------------------------
   */

  engine.printOrderBook(symbol);

  return 0;
}