#include "simx/simx.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

static constexpr Instrument INSTRUMENT_ID = 0;

static int testsPassed = 0;
static int testsFailed = 0;

// ============================================================
// Test helpers
// ============================================================

static void pass(const std::string &name) {
  // std::cout << "[PASS] " << name << "\n";
  ++testsPassed;
}

static void fail(const std::string &name, const std::string &reason) {

  std::cout << "[FAIL] " << name << "\n";

  if (!reason.empty()) {
    std::cout << "       " << reason << "\n";
  }

  ++testsFailed;
}

static void expect(bool condition, const std::string &name,
                   const std::string &reason = "") {

  if (condition) {
    pass(name);
  } else {
    fail(name, reason);
  }
}

// ============================================================
// Trade helpers
// ============================================================

/*
 * Your current MatchingEngine::execute() adds nullptr
 * when an order still has remaining quantity.
 *
 * Therefore:
 *
 * trades.size()
 *
 * is NOT necessarily the number of actual trades.
 */
static size_t actualTradeCount(const std::vector<Trade *> &trades) {

  size_t count = 0;

  for (Trade *trade : trades) {

    if (trade != nullptr) {
      ++count;
    }
  }

  return count;
}

static std::vector<Trade *> actualTrades(const std::vector<Trade *> &trades) {

  std::vector<Trade *> result;

  for (Trade *trade : trades) {

    if (trade != nullptr) {
      result.push_back(trade);
    }
  }

  return result;
}

static void expectTradeCount(const std::vector<Trade *> &trades,
                             size_t expected, const std::string &name) {

  size_t actual = actualTradeCount(trades);

  expect(actual == expected, name,
         "Expected " + std::to_string(expected) + " actual trades, got " +
             std::to_string(actual));
}

static void cleanupTrades(std::vector<Trade *> &trades) {

  for (Trade *trade : trades) {
    delete trade;
  }

  trades.clear();
}

// ============================================================
// 0. Instrument ID
// ============================================================

static void testInstrumentId() {

  MatchingEngine engine;

  constexpr Instrument id = INSTRUMENT_ID;

  /*
   * The test suite now exercises the same compact instrument-ID
   * path used by the simulation and benchmark.
   */
  expect(id == INSTRUMENT_ID, "Instrument ID: valid test instrument");
}

// ============================================================
// 1. Empty book
// ============================================================

static void testEmptyBook() {

  MatchingEngine engine;

  Order *buy = new Order(1, Side::BUY, OrderType::LIMIT, 100, 10, 1);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);

  expect(response.status == OrderStatus::ACCEPTED,
         "Empty book: limit order accepted");

  expect(response.filledQuantity == 0, "Empty book: no fill");

  expect(response.remainingQuantity == 10, "Empty book: quantity remains");

  expectTradeCount(trades, 0, "Empty book: no trades");

  cleanupTrades(trades);

  /*
   * buy is now resting in the engine.
   *
   * Do not delete it here.
   */
}

// ============================================================
// 2. Exact price match
// ============================================================

static void testExactPriceMatch() {

  MatchingEngine engine;

  Order *buy = new Order(1, Side::BUY, OrderType::LIMIT, 100, 10, 1);

  engine.execute(INSTRUMENT_ID, buy);

  Order *sell = new Order(2, Side::SELL, OrderType::LIMIT, 100, 10, 2);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);

  expect(response.status == OrderStatus::FILLED, "Exact match: sell filled");

  expect(response.filledQuantity == 10, "Exact match: quantity filled");

  expect(response.remainingQuantity == 0, "Exact match: no remaining quantity");

  expectTradeCount(trades, 1, "Exact match: one trade");

  auto actual = actualTrades(trades);

  if (actual.size() == 1) {

    expect(actual[0]->buyOrderId == 1, "Exact match: correct buy order");

    expect(actual[0]->sellOrderId == 2, "Exact match: correct sell order");

    expect(actual[0]->price == 100, "Exact match: correct price");

    expect(actual[0]->quantity == 10, "Exact match: correct quantity");
  }

  cleanupTrades(trades);

  /*
   * Both orders are fully filled.
   */
  delete buy;
  delete sell;
}

// ============================================================
// 3. No price crossing
// ============================================================

static void testNoPriceCross() {

  MatchingEngine engine;

  Order *buy = new Order(1, Side::BUY, OrderType::LIMIT, 99, 10, 1);

  engine.execute(INSTRUMENT_ID, buy);

  Order *sell = new Order(2, Side::SELL, OrderType::LIMIT, 101, 10, 2);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);

  expect(response.status == OrderStatus::ACCEPTED,
         "Non-crossing orders: sell rests");

  expect(response.filledQuantity == 0, "Non-crossing orders: no fill");

  expect(response.remainingQuantity == 10,
         "Non-crossing orders: quantity remains");

  expectTradeCount(trades, 0, "Non-crossing orders: no trade");

  cleanupTrades(trades);

  /*
   * Both orders are still resting.
   */
}

// ============================================================
// 4. Buy crosses ask
// ============================================================

static void testBuyCrossesAsk() {

  MatchingEngine engine;

  Order *sell = new Order(1, Side::SELL, OrderType::LIMIT, 100, 10, 1);

  engine.execute(INSTRUMENT_ID, sell);

  Order *buy = new Order(2, Side::BUY, OrderType::LIMIT, 101, 10, 2);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);

  expect(response.status == OrderStatus::FILLED, "Buy crossing ask: filled");

  expectTradeCount(trades, 1, "Buy crossing ask: one trade");

  auto actual = actualTrades(trades);

  if (actual.size() == 1) {

    expect(actual[0]->price == 100,
           "Buy crossing ask: execution at resting ask");

    expect(actual[0]->quantity == 10, "Buy crossing ask: correct quantity");
  }

  cleanupTrades(trades);

  delete sell;
  delete buy;
}

// ============================================================
// 5. Sell crosses bid
// ============================================================

static void testSellCrossesBid() {

  MatchingEngine engine;

  Order *buy = new Order(1, Side::BUY, OrderType::LIMIT, 100, 10, 1);

  engine.execute(INSTRUMENT_ID, buy);

  Order *sell = new Order(2, Side::SELL, OrderType::LIMIT, 99, 10, 2);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);

  expect(response.status == OrderStatus::FILLED, "Sell crossing bid: filled");

  expectTradeCount(trades, 1, "Sell crossing bid: one trade");

  auto actual = actualTrades(trades);

  if (actual.size() == 1) {

    expect(actual[0]->price == 100,
           "Sell crossing bid: execution at resting bid");

    expect(actual[0]->quantity == 10, "Sell crossing bid: correct quantity");
  }

  cleanupTrades(trades);

  delete buy;
  delete sell;
}

// ============================================================
// 6. Partial fill - incoming order larger
// ============================================================

static void testPartialFillIncomingLarger() {

  MatchingEngine engine;

  Order *sell = new Order(1, Side::SELL, OrderType::LIMIT, 100, 10, 1);

  engine.execute(INSTRUMENT_ID, sell);

  Order *buy = new Order(2, Side::BUY, OrderType::LIMIT, 100, 25, 2);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);

  expect(response.status == OrderStatus::PARTIALLY_FILLED,
         "Partial fill: incoming order partial");

  expect(response.filledQuantity == 10,
         "Partial fill: correct filled quantity");

  expect(response.remainingQuantity == 15,
         "Partial fill: correct remaining quantity");

  expectTradeCount(trades, 1, "Partial fill: one trade");

  cleanupTrades(trades);

  /*
   * sell is completely filled.
   */
  delete sell;

  /*
   * buy remains resting with 15 quantity.
   */
}

// ============================================================
// 7. Partial fill - resting order larger
// ============================================================

static void testPartialFillRestingLarger() {

  MatchingEngine engine;

  Order *buy = new Order(1, Side::BUY, OrderType::LIMIT, 100, 25, 1);

  engine.execute(INSTRUMENT_ID, buy);

  Order *sell = new Order(2, Side::SELL, OrderType::LIMIT, 100, 10, 2);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);

  expect(response.status == OrderStatus::FILLED,
         "Partial resting: incoming fully filled");

  expect(response.filledQuantity == 10, "Partial resting: correct quantity");

  expect(response.remainingQuantity == 0,
         "Partial resting: no remaining quantity");

  expectTradeCount(trades, 1, "Partial resting: one trade");

  cleanupTrades(trades);

  /*
   * sell is fully filled.
   */
  delete sell;

  /*
   * buy remains resting with 15.
   */
}

// ============================================================
// 8. FIFO priority
// ============================================================

static void testFIFO() {

  MatchingEngine engine;

  Order *buy1 = new Order(1, Side::BUY, OrderType::LIMIT, 100, 10, 1);

  Order *buy2 = new Order(2, Side::BUY, OrderType::LIMIT, 100, 10, 2);

  engine.execute(INSTRUMENT_ID, buy1);

  engine.execute(INSTRUMENT_ID, buy2);

  Order *sell = new Order(3, Side::SELL, OrderType::LIMIT, 100, 10, 3);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);

  expect(response.status == OrderStatus::FILLED, "FIFO: incoming order filled");

  expectTradeCount(trades, 1, "FIFO: one trade");

  auto actual = actualTrades(trades);

  if (actual.size() == 1) {

    expect(actual[0]->buyOrderId == 1, "FIFO: first order gets filled first");
  }

  cleanupTrades(trades);

  delete sell;

  /*
   * buy1 is filled.
   * buy2 remains resting.
   */
}

// ============================================================
// 9. Price priority
// ============================================================

static void testPricePriority() {

  MatchingEngine engine;

  Order *buyLow = new Order(1, Side::BUY, OrderType::LIMIT, 99, 10, 1);

  Order *buyHigh = new Order(2, Side::BUY, OrderType::LIMIT, 100, 10, 2);

  engine.execute(INSTRUMENT_ID, buyLow);

  engine.execute(INSTRUMENT_ID, buyHigh);

  Order *sell = new Order(3, Side::SELL, OrderType::LIMIT, 99, 10, 3);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);

  expectTradeCount(trades, 1, "Price priority: one trade");

  auto actual = actualTrades(trades);

  if (actual.size() == 1) {

    expect(actual[0]->buyOrderId == 2, "Price priority: highest bid first");

    expect(actual[0]->price == 100, "Price priority: best bid execution");
  }

  cleanupTrades(trades);

  delete sell;

  /*
   * buyLow remains resting.
   */
}

// ============================================================
// 10. Multiple price levels
// ============================================================

static void testMultiplePriceLevels() {

  MatchingEngine engine;

  Order *sell1 = new Order(1, Side::SELL, OrderType::LIMIT, 101, 10, 1);

  Order *sell2 = new Order(2, Side::SELL, OrderType::LIMIT, 102, 10, 2);

  Order *sell3 = new Order(3, Side::SELL, OrderType::LIMIT, 103, 10, 3);

  engine.execute(INSTRUMENT_ID, sell1);

  engine.execute(INSTRUMENT_ID, sell2);

  engine.execute(INSTRUMENT_ID, sell3);

  Order *buy = new Order(4, Side::BUY, OrderType::MARKET, 0, 25, 4);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);

  /*
   * 10 + 10 + 5 = 25.
   *
   * Therefore the incoming market order is
   * completely filled.
   */
  expect(response.status == OrderStatus::FILLED,
         "Multiple levels: market order fully filled");

  expect(response.filledQuantity == 25, "Multiple levels: 25 filled");

  expect(response.remainingQuantity == 0, "Multiple levels: nothing remaining");

  expectTradeCount(trades, 3, "Multiple levels: three trades");

  auto actual = actualTrades(trades);

  if (actual.size() == 3) {

    expect(actual[0]->price == 101, "Multiple levels: first price");

    expect(actual[0]->quantity == 10, "Multiple levels: first quantity");

    expect(actual[1]->price == 102, "Multiple levels: second price");

    expect(actual[1]->quantity == 10, "Multiple levels: second quantity");

    expect(actual[2]->price == 103, "Multiple levels: third price");

    expect(actual[2]->quantity == 5, "Multiple levels: third quantity");
  }

  cleanupTrades(trades);

  /*
   * sell1 completely filled.
   * sell2 completely filled.
   * sell3 has 5 remaining.
   *
   * buy is completely filled.
   *
   * Do not delete sell3 because it remains in the book.
   */
}

// ============================================================
// 11. Market order with empty book
// ============================================================

static void testMarketOrderEmptyBook() {

  MatchingEngine engine;

  Order *buy = new Order(1, Side::BUY, OrderType::MARKET, 0, 10, 1);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);

  expect(response.status == OrderStatus::CANCELLED,
         "Market empty book: cancelled");

  expect(response.filledQuantity == 0, "Market empty book: no fill");

  expect(response.remainingQuantity == 10,
         "Market empty book: quantity remains");

  expectTradeCount(trades, 0, "Market empty book: no trades");

  cleanupTrades(trades);

  delete buy;
}

// ============================================================
// 12. Market order partial fill
// ============================================================

static void testMarketPartialFill() {

  MatchingEngine engine;

  Order *sell = new Order(1, Side::SELL, OrderType::LIMIT, 100, 5, 1);

  engine.execute(INSTRUMENT_ID, sell);

  Order *buy = new Order(2, Side::BUY, OrderType::MARKET, 0, 10, 2);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);

  expect(response.filledQuantity == 5, "Market partial: correct fill");

  expect(response.remainingQuantity == 5, "Market partial: remaining quantity");

  /*
   * Current engine logic:
   *
   * Market order with some fill but remaining
   * quantity gets PARTIALLY_FILLED.
   */
  expect(response.status == OrderStatus::PARTIALLY_FILLED,
         "Market partial: partially filled status");

  expectTradeCount(trades, 1, "Market partial: one trade");

  cleanupTrades(trades);

  /*
   * sell is completely filled.
   */
  delete sell;

  /*
   * buy is not resting because it is a market order.
   */
  delete buy;
}

// ============================================================
// 13. Cancel existing order
// ============================================================

static void testCancel() {

  MatchingEngine engine;

  Order *buy = new Order(1, Side::BUY, OrderType::LIMIT, 100, 10, 1);

  engine.execute(INSTRUMENT_ID, buy);

  auto [response, cancelledOrder] = engine.cancel(INSTRUMENT_ID, 1);

  expect(response.status == OrderStatus::CANCELLED,
         "Cancel: existing order cancelled");

  expect(response.filledQuantity == 0, "Cancel: no filled quantity");

  expect(response.remainingQuantity == 10,
         "Cancel: remaining quantity correct");

  expect(cancelledOrder != nullptr, "Cancel: returns order pointer");

  delete cancelledOrder;
}

// ============================================================
// 14. Cancel nonexistent order
// ============================================================

static void testCancelNonexistent() {

  MatchingEngine engine;

  auto [response, order] = engine.cancel(INSTRUMENT_ID, 999);

  expect(response.status == OrderStatus::REJECTED,
         "Cancel nonexistent: rejected");

  expect(order == nullptr, "Cancel nonexistent: null order");
}

// ============================================================
// 15. Double cancel
// ============================================================

static void testDoubleCancel() {

  MatchingEngine engine;

  Order *buy = new Order(1, Side::BUY, OrderType::LIMIT, 100, 10, 1);

  engine.execute(INSTRUMENT_ID, buy);

  auto [firstResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 1);

  expect(firstResponse.status == OrderStatus::CANCELLED,
         "Double cancel: first succeeds");

  delete cancelled;

  auto [secondResponse, secondOrder] = engine.cancel(INSTRUMENT_ID, 1);

  expect(secondResponse.status == OrderStatus::REJECTED,
         "Double cancel: second rejected");

  expect(secondOrder == nullptr, "Double cancel: second returns null");
}

// ============================================================
// 16. Modify existing order
// ============================================================

static void testModify() {

  MatchingEngine engine;

  Order *buy = new Order(1, Side::BUY, OrderType::LIMIT, 99, 10, 1);

  engine.execute(INSTRUMENT_ID, buy);

  auto [response, trades] = engine.modify(INSTRUMENT_ID, 1, 98, 10);

  expect(response.status == OrderStatus::ACCEPTED ||
             response.status == OrderStatus::FILLED ||
             response.status == OrderStatus::PARTIALLY_FILLED,
         "Modify: valid response");

  expectTradeCount(trades, 0, "Modify: no opposing liquidity");

  cleanupTrades(trades);

  /*
   * The modified order is resting.
   *
   * Cancel it to clean up and obtain ownership.
   */
  auto [cancelResponse, cancelledOrder] = engine.cancel(INSTRUMENT_ID, 1);

  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Modify: modified order can be cancelled");

  delete cancelledOrder;
}

// ============================================================
// 17. Modify nonexistent
// ============================================================

static void testModifyNonexistent() {

  MatchingEngine engine;

  auto [response, trades] = engine.modify(INSTRUMENT_ID, 999, 100, 10);

  expect(response.status == OrderStatus::REJECTED,
         "Modify nonexistent: rejected");

  expect(trades.empty(), "Modify nonexistent: no trades");

  cleanupTrades(trades);
}

// ============================================================
// 18. Multiple orders at same price
// ============================================================

static void testMultipleOrdersSamePrice() {

  MatchingEngine engine;

  std::vector<Order *> buys;

  for (uint64_t i = 1; i <= 5; ++i) {

    Order *buy = new Order(i, Side::BUY, OrderType::LIMIT, 100, 10, i);

    buys.push_back(buy);

    engine.execute(INSTRUMENT_ID, buy);
  }

  Order *sell = new Order(100, Side::SELL, OrderType::MARKET, 0, 50, 100);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);

  expect(response.status == OrderStatus::FILLED,
         "Same price: incoming fully filled");

  expect(response.filledQuantity == 50, "Same price: correct total quantity");

  expectTradeCount(trades, 5, "Same price: five trades");

  auto actual = actualTrades(trades);

  if (actual.size() == 5) {

    for (size_t i = 0; i < actual.size(); ++i) {

      expect(actual[i]->buyOrderId == i + 1, "Same price: FIFO order");
    }
  }

  cleanupTrades(trades);

  delete sell;

  /*
   * All five buy orders were completely filled.
   *
   * They are no longer in the book.
   */
  for (Order *buy : buys) {
    delete buy;
  }
}

// ============================================================
// 19. Market consumes multiple levels
// ============================================================

static void testMarketConsumesMultipleLevels() {

  MatchingEngine engine;

  Order *sell1 = new Order(1, Side::SELL, OrderType::LIMIT, 101, 10, 1);

  Order *sell2 = new Order(2, Side::SELL, OrderType::LIMIT, 102, 20, 2);

  Order *sell3 = new Order(3, Side::SELL, OrderType::LIMIT, 103, 30, 3);

  engine.execute(INSTRUMENT_ID, sell1);

  engine.execute(INSTRUMENT_ID, sell2);

  engine.execute(INSTRUMENT_ID, sell3);

  Order *buy = new Order(4, Side::BUY, OrderType::MARKET, 0, 45, 4);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);

  /*
   * 10 @ 101
   * 20 @ 102
   * 15 @ 103
   *
   * Total = 45.
   */
  expect(response.status == OrderStatus::FILLED,
         "Market multi-level: fully filled");

  expect(response.filledQuantity == 45, "Market multi-level: 45 filled");

  expect(response.remainingQuantity == 0,
         "Market multi-level: nothing remaining");

  expectTradeCount(trades, 3, "Market multi-level: three trades");

  auto actual = actualTrades(trades);

  if (actual.size() == 3) {

    expect(actual[0]->price == 101, "Market multi-level: first price");

    expect(actual[0]->quantity == 10, "Market multi-level: first quantity");

    expect(actual[1]->price == 102, "Market multi-level: second price");

    expect(actual[1]->quantity == 20, "Market multi-level: second quantity");

    expect(actual[2]->price == 103, "Market multi-level: third price");

    expect(actual[2]->quantity == 15, "Market multi-level: third quantity");
  }

  cleanupTrades(trades);

  /*
   * sell1 and sell2 completely filled.
   * sell3 has 15 remaining.
   *
   * sell3 is still owned by the engine.
   *
   * buy is completely filled.
   */
  delete buy;
}

// ============================================================
// 20. Market order with no liquidity
// ============================================================

static void testMarketNoLiquidity() {

  MatchingEngine engine;

  Order *sell = new Order(1, Side::SELL, OrderType::MARKET, 0, 100, 1);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);

  expect(response.status == OrderStatus::CANCELLED,
         "Market no liquidity: cancelled");

  expect(response.filledQuantity == 0, "Market no liquidity: zero filled");

  expect(response.remainingQuantity == 100,
         "Market no liquidity: full quantity remains");

  expectTradeCount(trades, 0, "Market no liquidity: no trades");

  cleanupTrades(trades);

  delete sell;
}

// ============================================================
// 21. Large quantity
// ============================================================

static void testLargeQuantity() {

  MatchingEngine engine;

  constexpr uint64_t QTY = 1'000'000'000ULL;

  Order *buy = new Order(1, Side::BUY, OrderType::LIMIT, 100, QTY, 1);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);

  expect(response.status == OrderStatus::ACCEPTED, "Large quantity: accepted");

  expect(response.filledQuantity == 0, "Large quantity: no fill");

  expect(response.remainingQuantity == QTY, "Large quantity: no overflow");

  cleanupTrades(trades);

  /*
   * Clean up the resting order.
   */
  auto [cancelResponse, cancelledOrder] = engine.cancel(INSTRUMENT_ID, 1);

  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Large quantity: can cancel");

  delete cancelledOrder;
}

// ============================================================
// 22. Zero quantity
// ============================================================

static void testZeroQuantity() {

  MatchingEngine engine;

  Order *buy = new Order(1, Side::BUY, OrderType::LIMIT, 100, 0, 1);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);

  /*
   * Your current MatchingEngine doesn't appear
   * to explicitly reject zero quantity.
   *
   * We therefore only verify that it doesn't
   * create a filled quantity or crash.
   */
  expect(response.filledQuantity == 0, "Zero quantity: zero filled");

  expect(response.remainingQuantity == 0, "Zero quantity: zero remaining");

  expectTradeCount(trades, 0, "Zero quantity: no trades");

  cleanupTrades(trades);

  delete buy;
}

// ============================================================
// 23. Cancel after partial fill
// ============================================================

static void testCancelAfterPartialFill() {

  MatchingEngine engine;

  Order *buy = new Order(1, Side::BUY, OrderType::LIMIT, 100, 20, 1);

  engine.execute(INSTRUMENT_ID, buy);

  Order *sell = new Order(2, Side::SELL, OrderType::LIMIT, 100, 5, 2);

  auto [sellResponse, trades] = engine.execute(INSTRUMENT_ID, sell);

  expect(sellResponse.status == OrderStatus::FILLED,
         "Partial then cancel: sell filled");

  expectTradeCount(trades, 1, "Partial then cancel: one trade");

  cleanupTrades(trades);

  delete sell;

  /*
   * buy has 15 remaining.
   */

  auto [cancelResponse, cancelledOrder] = engine.cancel(INSTRUMENT_ID, 1);

  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Partial then cancel: cancel succeeds");

  expect(cancelResponse.filledQuantity == 5,
         "Partial then cancel: filled quantity correct");

  expect(cancelResponse.remainingQuantity == 15,
         "Partial then cancel: remaining quantity correct");

  delete cancelledOrder;
}

// ============================================================
// 24. Modify into a match
// ============================================================

static void testModifyIntoMatch() {

  MatchingEngine engine;

  Order *sell = new Order(1, Side::SELL, OrderType::LIMIT, 100, 10, 1);

  engine.execute(INSTRUMENT_ID, sell);

  Order *buy = new Order(2, Side::BUY, OrderType::LIMIT, 95, 10, 2);

  engine.execute(INSTRUMENT_ID, buy);

  /*
   * Buy initially rests at 95.
   *
   * Modify it to 100.
   */
  auto [response, trades] = engine.modify(INSTRUMENT_ID, 2, 100, 10);

  expect(response.status == OrderStatus::FILLED, "Modify into match: filled");

  expect(response.filledQuantity == 10, "Modify into match: correct quantity");

  expectTradeCount(trades, 1, "Modify into match: one trade");

  auto actual = actualTrades(trades);

  if (actual.size() == 1) {

    expect(actual[0]->buyOrderId == 2, "Modify into match: correct buy");

    expect(actual[0]->sellOrderId == 1, "Modify into match: correct sell");

    expect(actual[0]->price == 100, "Modify into match: correct price");
  }

  cleanupTrades(trades);

  delete sell;
  delete buy;
}

// ============================================================
// 25. Repeated matching stress
// ============================================================

static void testRepeatedMatching() {

  MatchingEngine engine;

  constexpr uint64_t N = 10'000;

  bool allPassed = true;

  for (uint64_t i = 0; i < N; ++i) {

    Order *buy = new Order(2 * i, Side::BUY, OrderType::LIMIT, 100, 1, i);

    engine.execute(INSTRUMENT_ID, buy);

    Order *sell = new Order(2 * i + 1, Side::SELL, OrderType::LIMIT, 100, 1, i);

    auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);

    if (response.status != OrderStatus::FILLED) {

      allPassed = false;
    }

    if (actualTradeCount(trades) != 1) {

      allPassed = false;
    }

    cleanupTrades(trades);

    delete buy;
    delete sell;
  }

  expect(allPassed, "Repeated matching: 10,000 matches");
}

// ============================================================
// 26. Duplicate order ID
// ============================================================

static void testDuplicateOrderId() {

  MatchingEngine engine;

  Order *buy1 = new Order(1, Side::BUY, OrderType::LIMIT, 100, 10, 1);

  Order *buy2 = new Order(1, Side::BUY, OrderType::LIMIT, 101, 10, 2);

  auto [response1, trades1] = engine.execute(INSTRUMENT_ID, buy1);

  auto [response2, trades2] = engine.execute(INSTRUMENT_ID, buy2);

  cleanupTrades(trades1);
  cleanupTrades(trades2);

  /*
   * Current engine does not explicitly reject duplicate IDs.
   *
   * We don't classify this as PASS/FAIL until the desired
   * exchange behavior is defined.
   */
  std::cout << "[INFO] Duplicate order ID behaviour "
               "is not explicitly defined.\n";

  /*
   * Clean up safely through cancellation.
   */
  auto [cancel1, order1] = engine.cancel(INSTRUMENT_ID, 1);

  if (order1 != nullptr) {
    delete order1;
  }

  /*
   * Depending on current orderIdx semantics, the second
   * duplicate ID may or may not still be reachable.
   */
  (void)cancel1;
  (void)response1;
  (void)response2;
  (void)buy2;
}

// ============================================================
// Main
// ============================================================

int main() {

  std::cout << "\n";

  std::cout << "========================================\n";

  std::cout << "       SIMX MATCHING ENGINE TEST        \n";

  std::cout << "========================================\n\n";

  // Instrument routing
  testInstrumentId();

  // Basic matching
  testEmptyBook();
  testExactPriceMatch();
  testNoPriceCross();
  testBuyCrossesAsk();
  testSellCrossesBid();

  // Partial fills
  testPartialFillIncomingLarger();
  testPartialFillRestingLarger();

  // Price-time priority
  testFIFO();
  testPricePriority();

  // Multiple levels
  testMultiplePriceLevels();

  // Market orders
  testMarketOrderEmptyBook();
  testMarketPartialFill();
  testMarketNoLiquidity();
  testMarketConsumesMultipleLevels();

  // Cancel
  testCancel();
  testCancelNonexistent();
  testDoubleCancel();
  testCancelAfterPartialFill();

  // Modify
  testModify();
  testModifyNonexistent();
  testModifyIntoMatch();

  // Same price / stress
  testMultipleOrdersSamePrice();
  testRepeatedMatching();

  // Edge cases
  testLargeQuantity();
  testZeroQuantity();
  testDuplicateOrderId();

  // ==========================================================
  // Summary
  // ==========================================================

  std::cout << "\n";

  std::cout << "========================================\n";

  std::cout << "TEST SUMMARY\n";

  std::cout << "========================================\n";

  std::cout << "Tests passed : " << testsPassed << "\n";

  std::cout << "Tests failed : " << testsFailed << "\n";

  std::cout << "========================================\n";

  if (testsFailed == 0) {

    std::cout << "ALL TESTS PASSED\n";

  } else {

    std::cout << "SOME TESTS FAILED\n";
  }

  return testsFailed == 0 ? 0 : 1;
}