#include "simx/simx.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

static constexpr Instrument INSTRUMENT_ID = 0;
static constexpr uint64_t TEST_PRICE = 50000;
static constexpr uint64_t BID_1 = TEST_PRICE - 1;
static constexpr uint64_t BID_2 = TEST_PRICE - 2;
static constexpr uint64_t ASK_1 = TEST_PRICE + 1;
static constexpr uint64_t ASK_2 = TEST_PRICE + 2;
static constexpr uint64_t ASK_3 = TEST_PRICE + 3;

static int testsPassed = 0;
static int testsFailed = 0;

static void pass(const std::string &) { ++testsPassed; }

static void fail(const std::string &name, const std::string &reason = "") {
  std::cout << "[FAIL] " << name;
  if (!reason.empty())
    std::cout << " — " << reason;
  std::cout << '\n';
  ++testsFailed;
}

static void expect(bool condition, const std::string &name,
                   const std::string &reason = "") {
  if (condition)
    pass(name);
  else
    fail(name, reason);
}

static size_t actualTradeCount(const std::vector<Trade *> &trades) {
  size_t count = 0;
  for (Trade *trade : trades)
    if (trade != nullptr)
      ++count;
  return count;
}

static std::vector<Trade *> actualTrades(const std::vector<Trade *> &trades) {
  std::vector<Trade *> result;
  for (Trade *trade : trades)
    if (trade != nullptr)
      result.push_back(trade);
  return result;
}

static void cleanupTrades(std::vector<Trade *> &trades) {
  for (Trade *trade : trades)
    delete trade;
  trades.clear();
}

static Order *limitOrder(uint64_t id, Side side, uint64_t price,
                         uint64_t quantity, uint64_t ts = 1) {
  return new Order(id, side, OrderType::LIMIT, price, quantity, ts);
}

static Order *marketOrder(uint64_t id, Side side, uint64_t quantity,
                          uint64_t ts = 1) {
  return new Order(id, side, OrderType::MARKET, 0, quantity, ts);
}

// ============================================================
// Basic matching
// ============================================================

static void testEmptyBook() {
  MatchingEngine engine;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 10);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);

  expect(response.status == OrderStatus::ACCEPTED, "Empty book: accepted");
  expect(response.filledQuantity == 0, "Empty book: zero filled");
  expect(response.remainingQuantity == 10, "Empty book: quantity remains");
  expect(actualTradeCount(trades) == 0, "Empty book: no trades");

  cleanupTrades(trades);
}

static void testExactPriceMatch() {
  MatchingEngine engine;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 10, 1);
  engine.execute(INSTRUMENT_ID, buy);

  Order *sell = limitOrder(2, Side::SELL, TEST_PRICE, 10, 2);
  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);
  auto actual = actualTrades(trades);

  expect(response.status == OrderStatus::FILLED, "Exact match: filled");
  expect(response.filledQuantity == 10, "Exact match: filled quantity");
  expect(response.remainingQuantity == 0, "Exact match: no remaining");
  expect(actual.size() == 1, "Exact match: one trade");

  if (actual.size() == 1) {
    expect(actual[0]->buyOrderId == 1, "Exact match: buy ID");
    expect(actual[0]->sellOrderId == 2, "Exact match: sell ID");
    expect(actual[0]->price == TEST_PRICE, "Exact match: price");
    expect(actual[0]->quantity == 10, "Exact match: quantity");
  }

  cleanupTrades(trades);
  delete buy;
  delete sell;
}

static void testNoPriceCross() {
  MatchingEngine engine;
  Order *buy = limitOrder(1, Side::BUY, BID_1, 10, 1);
  engine.execute(INSTRUMENT_ID, buy);

  Order *sell = limitOrder(2, Side::SELL, ASK_1, 10, 2);
  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);

  expect(response.status == OrderStatus::ACCEPTED, "No cross: accepted");
  expect(response.filledQuantity == 0, "No cross: zero filled");
  expect(response.remainingQuantity == 10, "No cross: quantity remains");
  expect(actualTradeCount(trades) == 0, "No cross: no trade");

  cleanupTrades(trades);
}

static void testBuyCrossesAsk() {
  MatchingEngine engine;
  Order *sell = limitOrder(1, Side::SELL, TEST_PRICE, 10, 1);
  engine.execute(INSTRUMENT_ID, sell);

  Order *buy = limitOrder(2, Side::BUY, TEST_PRICE + 1, 10, 2);
  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);
  auto actual = actualTrades(trades);

  expect(response.status == OrderStatus::FILLED, "Buy crosses ask: filled");
  expect(actual.size() == 1, "Buy crosses ask: one trade");

  if (actual.size() == 1) {
    expect(actual[0]->price == TEST_PRICE,
           "Buy crosses ask: resting ask price");
    expect(actual[0]->quantity == 10, "Buy crosses ask: quantity");
  }

  cleanupTrades(trades);
  delete sell;
  delete buy;
}

static void testSellCrossesBid() {
  MatchingEngine engine;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 10, 1);
  engine.execute(INSTRUMENT_ID, buy);

  Order *sell = limitOrder(2, Side::SELL, TEST_PRICE - 1, 10, 2);
  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);
  auto actual = actualTrades(trades);

  expect(response.status == OrderStatus::FILLED, "Sell crosses bid: filled");
  expect(actual.size() == 1, "Sell crosses bid: one trade");

  if (actual.size() == 1) {
    expect(actual[0]->price == TEST_PRICE,
           "Sell crosses bid: resting bid price");
    expect(actual[0]->quantity == 10, "Sell crosses bid: quantity");
  }

  cleanupTrades(trades);
  delete buy;
  delete sell;
}

// ============================================================
// Partial fills
// ============================================================

static void testIncomingOrderLarger() {
  MatchingEngine engine;
  Order *sell = limitOrder(1, Side::SELL, TEST_PRICE, 10, 1);
  engine.execute(INSTRUMENT_ID, sell);

  Order *buy = limitOrder(2, Side::BUY, TEST_PRICE, 25, 2);
  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);

  expect(response.status == OrderStatus::PARTIALLY_FILLED,
         "Partial incoming: status");
  expect(response.filledQuantity == 10, "Partial incoming: filled quantity");
  expect(response.remainingQuantity == 15,
         "Partial incoming: remaining quantity");
  expect(actualTradeCount(trades) == 1, "Partial incoming: one trade");

  cleanupTrades(trades);
  delete sell;

  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 2);
  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Partial incoming: remaining order cancellable");
  expect(cancelResponse.remainingQuantity == 15,
         "Partial incoming: remaining quantity preserved");
  delete cancelled;
}

static void testRestingOrderLarger() {
  MatchingEngine engine;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 25, 1);
  engine.execute(INSTRUMENT_ID, buy);

  Order *sell = limitOrder(2, Side::SELL, TEST_PRICE, 10, 2);
  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);

  expect(response.status == OrderStatus::FILLED,
         "Partial resting: incoming filled");
  expect(response.filledQuantity == 10, "Partial resting: filled quantity");
  expect(response.remainingQuantity == 0, "Partial resting: no remaining");

  cleanupTrades(trades);
  delete sell;

  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 1);
  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Partial resting: maker remains");
  expect(cancelResponse.remainingQuantity == 15,
         "Partial resting: maker has 15 remaining");
  delete cancelled;
}

// ============================================================
// Price-time priority
// ============================================================

static void testFIFO() {
  MatchingEngine engine;
  Order *buy1 = limitOrder(1, Side::BUY, TEST_PRICE, 10, 1);
  Order *buy2 = limitOrder(2, Side::BUY, TEST_PRICE, 10, 2);

  engine.execute(INSTRUMENT_ID, buy1);
  engine.execute(INSTRUMENT_ID, buy2);

  Order *sell = limitOrder(3, Side::SELL, TEST_PRICE, 10, 3);
  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);
  auto actual = actualTrades(trades);

  expect(response.status == OrderStatus::FILLED, "FIFO: incoming filled");
  expect(actual.size() == 1, "FIFO: one trade");

  if (actual.size() == 1)
    expect(actual[0]->buyOrderId == 1, "FIFO: oldest order first");

  cleanupTrades(trades);
  delete sell;

  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 2);
  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "FIFO: second order remains");
  delete cancelled;
}

static void testPricePriority() {
  MatchingEngine engine;
  Order *low = limitOrder(1, Side::BUY, BID_1, 10, 1);
  Order *high = limitOrder(2, Side::BUY, TEST_PRICE, 10, 2);

  engine.execute(INSTRUMENT_ID, low);
  engine.execute(INSTRUMENT_ID, high);

  Order *sell = limitOrder(3, Side::SELL, BID_1, 10, 3);
  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);
  auto actual = actualTrades(trades);

  expect(response.status == OrderStatus::FILLED,
         "Price priority: incoming filled");
  expect(actual.size() == 1, "Price priority: one trade");

  if (actual.size() == 1) {
    expect(actual[0]->buyOrderId == 2, "Price priority: best bid first");
    expect(actual[0]->price == TEST_PRICE,
           "Price priority: best bid execution");
  }

  cleanupTrades(trades);
  delete sell;

  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 1);
  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Price priority: lower bid remains");
  delete cancelled;
}

// ============================================================
// Market orders / multiple price levels
// ============================================================

static void testMarketConsumesMultipleLevels() {
  MatchingEngine engine;

  Order *sell1 = limitOrder(1, Side::SELL, ASK_1, 10, 1);
  Order *sell2 = limitOrder(2, Side::SELL, ASK_2, 20, 2);
  Order *sell3 = limitOrder(3, Side::SELL, ASK_3, 30, 3);

  engine.execute(INSTRUMENT_ID, sell1);
  engine.execute(INSTRUMENT_ID, sell2);
  engine.execute(INSTRUMENT_ID, sell3);

  Order *buy = marketOrder(4, Side::BUY, 45, 4);
  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);
  auto actual = actualTrades(trades);

  expect(response.status == OrderStatus::FILLED, "Market multi-level: filled");
  expect(response.filledQuantity == 45, "Market multi-level: quantity");
  expect(response.remainingQuantity == 0, "Market multi-level: no remaining");
  expect(actual.size() == 3, "Market multi-level: three trades");

  if (actual.size() == 3) {
    expect(actual[0]->price == ASK_1 && actual[0]->quantity == 10,
           "Market multi-level: first level");
    expect(actual[1]->price == ASK_2 && actual[1]->quantity == 20,
           "Market multi-level: second level");
    expect(actual[2]->price == ASK_3 && actual[2]->quantity == 15,
           "Market multi-level: third level");
  }

  cleanupTrades(trades);
  delete buy;

  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 3);
  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Market multi-level: residual ask remains");
  delete cancelled;
}

static void testMarketEmptyBook() {
  MatchingEngine engine;
  Order *buy = marketOrder(1, Side::BUY, 10);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);

  expect(response.status == OrderStatus::REJECTED, "Market empty: rejected");
  expect(response.filledQuantity == 0, "Market empty: zero filled");
  expect(response.remainingQuantity == 10, "Market empty: quantity remains");
  expect(actualTradeCount(trades) == 0, "Market empty: no trades");

  cleanupTrades(trades);
  delete buy;
}

static void testMarketPartialFill() {
  MatchingEngine engine;
  Order *sell = limitOrder(1, Side::SELL, TEST_PRICE, 5, 1);
  engine.execute(INSTRUMENT_ID, sell);

  Order *buy = marketOrder(2, Side::BUY, 10, 2);
  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);

  expect(response.status == OrderStatus::PARTIALLY_FILLED,
         "Market partial: status");
  expect(response.filledQuantity == 5, "Market partial: filled");
  expect(response.remainingQuantity == 5, "Market partial: remaining");
  expect(actualTradeCount(trades) == 1, "Market partial: one trade");

  cleanupTrades(trades);
  delete sell;
  delete buy;
}

// ============================================================
// Cancel lifecycle
// ============================================================

static void testCancelExisting() {
  MatchingEngine engine;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 10);
  engine.execute(INSTRUMENT_ID, buy);

  auto [response, cancelled] = engine.cancel(INSTRUMENT_ID, 1);

  expect(response.status == OrderStatus::CANCELLED, "Cancel: existing order");
  expect(response.filledQuantity == 0, "Cancel: filled quantity");
  expect(response.remainingQuantity == 10, "Cancel: remaining quantity");
  expect(cancelled != nullptr, "Cancel: returns order");

  delete cancelled;
}

static void testCancelNonexistent() {
  MatchingEngine engine;
  auto [response, cancelled] = engine.cancel(INSTRUMENT_ID, 999999);

  expect(response.status == OrderStatus::REJECTED,
         "Cancel nonexistent: rejected");
  expect(cancelled == nullptr, "Cancel nonexistent: null order");
}

static void testDoubleCancel() {
  MatchingEngine engine;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 10);
  engine.execute(INSTRUMENT_ID, buy);

  auto [firstResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 1);

  expect(firstResponse.status == OrderStatus::CANCELLED,
         "Double cancel: first succeeds");
  delete cancelled;

  auto [secondResponse, secondOrder] = engine.cancel(INSTRUMENT_ID, 1);

  expect(secondResponse.status == OrderStatus::REJECTED,
         "Double cancel: second rejected");
  expect(secondOrder == nullptr, "Double cancel: second null");
}

static void testCancelAfterPartialFill() {
  MatchingEngine engine;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 20);
  engine.execute(INSTRUMENT_ID, buy);

  Order *sell = limitOrder(2, Side::SELL, TEST_PRICE, 5);
  auto [sellResponse, trades] = engine.execute(INSTRUMENT_ID, sell);

  expect(sellResponse.status == OrderStatus::FILLED,
         "Cancel after partial: incoming filled");
  expect(actualTradeCount(trades) == 1, "Cancel after partial: one trade");

  cleanupTrades(trades);
  delete sell;

  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 1);

  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Cancel after partial: succeeds");
  expect(cancelResponse.filledQuantity == 5,
         "Cancel after partial: filled quantity");
  expect(cancelResponse.remainingQuantity == 15,
         "Cancel after partial: remaining quantity");

  delete cancelled;
}

// ============================================================
// Modify lifecycle
// ============================================================

static void testModifyQuantity() {
  MatchingEngine engine;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 20);
  engine.execute(INSTRUMENT_ID, buy);

  auto [response, trades] = engine.modify(INSTRUMENT_ID, 1, TEST_PRICE, 10);

  expect(response.status != OrderStatus::REJECTED, "Modify quantity: accepted");
  expect(actualTradeCount(trades) == 0, "Modify quantity: no trade");

  cleanupTrades(trades);

  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 1);

  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Modify quantity: remains active");
  expect(cancelResponse.remainingQuantity == 10,
         "Modify quantity: quantity updated");

  delete cancelled;
}

static void testModifyPrice() {
  MatchingEngine engine;
  Order *buy = limitOrder(1, Side::BUY, BID_2, 10);
  engine.execute(INSTRUMENT_ID, buy);

  auto [response, trades] = engine.modify(INSTRUMENT_ID, 1, BID_1, 10);

  expect(response.status != OrderStatus::REJECTED, "Modify price: accepted");
  expect(actualTradeCount(trades) == 0, "Modify price: no trade");

  cleanupTrades(trades);

  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 1);

  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Modify price: remains active");

  delete cancelled;
}

static void testModifyIntoMatch() {
  MatchingEngine engine;
  Order *sell = limitOrder(1, Side::SELL, TEST_PRICE, 10);
  engine.execute(INSTRUMENT_ID, sell);

  Order *buy = limitOrder(2, Side::BUY, BID_2, 10);
  engine.execute(INSTRUMENT_ID, buy);

  auto [response, trades] = engine.modify(INSTRUMENT_ID, 2, TEST_PRICE, 10);
  auto actual = actualTrades(trades);

  expect(response.status == OrderStatus::FILLED, "Modify into match: filled");
  expect(response.filledQuantity == 10, "Modify into match: quantity");
  expect(actual.size() == 1, "Modify into match: one trade");

  if (actual.size() == 1) {
    expect(actual[0]->buyOrderId == 2, "Modify into match: buy ID");
    expect(actual[0]->sellOrderId == 1, "Modify into match: sell ID");
    expect(actual[0]->price == TEST_PRICE, "Modify into match: price");
  }

  cleanupTrades(trades);
  delete sell;
  delete buy;
}

static void testModifyNonexistent() {
  MatchingEngine engine;

  auto [response, trades] =
      engine.modify(INSTRUMENT_ID, 999999, TEST_PRICE, 10);

  expect(response.status == OrderStatus::REJECTED,
         "Modify nonexistent: rejected");
  expect(actualTradeCount(trades) == 0, "Modify nonexistent: no trades");

  cleanupTrades(trades);
}

// ============================================================
// Order index / state consistency
// ============================================================

static void testDuplicateOrderId() {
  MatchingEngine engine;

  Order *first = limitOrder(1, Side::BUY, TEST_PRICE, 10, 1);
  auto [firstResponse, firstTrades] = engine.execute(INSTRUMENT_ID, first);

  expect(firstResponse.status == OrderStatus::ACCEPTED,
         "Duplicate ID: first accepted");
  cleanupTrades(firstTrades);

  Order *duplicate = limitOrder(1, Side::SELL, TEST_PRICE, 10, 2);
  auto [secondResponse, secondTrades] =
      engine.execute(INSTRUMENT_ID, duplicate);

  expect(secondResponse.status == OrderStatus::REJECTED,
         "Duplicate ID: second rejected");
  expect(actualTradeCount(secondTrades) == 0, "Duplicate ID: no trade");

  cleanupTrades(secondTrades);
  delete duplicate;

  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 1);

  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Duplicate ID: original remains valid");
  delete cancelled;
}

static void testStateAfterFullFill() {
  MatchingEngine engine;

  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 10);
  engine.execute(INSTRUMENT_ID, buy);

  Order *sell = limitOrder(2, Side::SELL, TEST_PRICE, 10);
  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);

  expect(response.status == OrderStatus::FILLED,
         "Full fill state: incoming filled");
  cleanupTrades(trades);

  auto [buyCancel, buyPtr] = engine.cancel(INSTRUMENT_ID, 1);
  auto [sellCancel, sellPtr] = engine.cancel(INSTRUMENT_ID, 2);

  expect(buyCancel.status == OrderStatus::REJECTED,
         "Full fill state: maker removed");
  expect(sellCancel.status == OrderStatus::REJECTED,
         "Full fill state: taker removed");
  expect(buyPtr == nullptr, "Full fill state: maker absent");
  expect(sellPtr == nullptr, "Full fill state: taker absent");

  delete buy;
  delete sell;
}

static void testStateAfterPartialFill() {
  MatchingEngine engine;

  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 20);
  engine.execute(INSTRUMENT_ID, buy);

  Order *sell = limitOrder(2, Side::SELL, TEST_PRICE, 5);
  auto [response, trades] = engine.execute(INSTRUMENT_ID, sell);

  expect(response.status == OrderStatus::FILLED,
         "Partial state: incoming filled");
  expect(response.filledQuantity == 5, "Partial state: filled quantity");

  cleanupTrades(trades);
  delete sell;

  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 1);

  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Partial state: maker remains indexed");
  expect(cancelResponse.remainingQuantity == 15,
         "Partial state: maker has 15 remaining");

  delete cancelled;
}

// ============================================================
// Trade generation
// ============================================================

static void testTradeIDsIncrease() {
  MatchingEngine engine;

  Order *buy1 = limitOrder(1, Side::BUY, TEST_PRICE, 10, 1);
  engine.execute(INSTRUMENT_ID, buy1);

  Order *sell1 = limitOrder(2, Side::SELL, TEST_PRICE, 10, 2);
  auto [r1, trades1] = engine.execute(INSTRUMENT_ID, sell1);
  auto actual1 = actualTrades(trades1);

  expect(actual1.size() == 1, "Trade IDs: first trade exists");

  uint64_t firstTradeId = actual1.empty() ? 0 : actual1[0]->tradeId;

  cleanupTrades(trades1);
  delete buy1;
  delete sell1;

  Order *buy2 = limitOrder(3, Side::BUY, TEST_PRICE, 10, 3);
  engine.execute(INSTRUMENT_ID, buy2);

  Order *sell2 = limitOrder(4, Side::SELL, TEST_PRICE, 10, 4);
  auto [r2, trades2] = engine.execute(INSTRUMENT_ID, sell2);
  auto actual2 = actualTrades(trades2);

  expect(actual2.size() == 1, "Trade IDs: second trade exists");

  if (!actual1.empty() && !actual2.empty()) {
    expect(actual2[0]->tradeId > firstTradeId,
           "Trade IDs: strictly increasing");
  }

  cleanupTrades(trades2);
  delete buy2;
  delete sell2;

  (void)r1;
  (void)r2;
}

// ============================================================
// Stress / regression
// ============================================================

static void testRepeatedMatching() {
  MatchingEngine engine;
  constexpr uint64_t N = 10000;
  bool allPassed = true;

  for (uint64_t i = 0; i < N; ++i) {
    const uint64_t buyId = 2 * i + 1;
    const uint64_t sellId = 2 * i + 2;

    Order *buy = limitOrder(buyId, Side::BUY, TEST_PRICE, 1, i * 2);
    auto [buyResponse, buyTrades] = engine.execute(INSTRUMENT_ID, buy);

    if (buyResponse.status != OrderStatus::ACCEPTED ||
        actualTradeCount(buyTrades) != 0) {
      allPassed = false;
    }
    cleanupTrades(buyTrades);

    Order *sell = limitOrder(sellId, Side::SELL, TEST_PRICE, 1, i * 2 + 1);
    auto [sellResponse, sellTrades] = engine.execute(INSTRUMENT_ID, sell);

    if (sellResponse.status != OrderStatus::FILLED ||
        sellResponse.filledQuantity != 1 ||
        sellResponse.remainingQuantity != 0 ||
        actualTradeCount(sellTrades) != 1) {
      allPassed = false;
    }

    cleanupTrades(sellTrades);
    delete buy;
    delete sell;
  }

  expect(allPassed, "Repeated matching: 10,000 matches");
}

static void testLargeQuantity() {
  MatchingEngine engine;
  constexpr uint64_t QTY = 1'000'000'000ULL;

  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, QTY);
  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);

  expect(response.status == OrderStatus::ACCEPTED, "Large quantity: accepted");
  expect(response.filledQuantity == 0, "Large quantity: zero filled");
  expect(response.remainingQuantity == QTY, "Large quantity: no overflow");

  cleanupTrades(trades);

  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 1);

  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Large quantity: cancel succeeds");
  expect(cancelResponse.remainingQuantity == QTY,
         "Large quantity: quantity preserved");

  delete cancelled;
}

// ============================================================
// Instrument routing
// ============================================================

static void testValidInstrumentRouting() {
  MatchingEngine engine;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 10);

  auto [response, trades] = engine.execute(INSTRUMENT_ID, buy);

  expect(response.status == OrderStatus::ACCEPTED,
         "Instrument routing: valid instrument");

  cleanupTrades(trades);

  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 1);

  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Instrument routing: order on expected book");

  delete cancelled;
}

static void testWrongInstrumentCancel() {
  MatchingEngine engine;
  Order order{1, Side::BUY, OrderType::LIMIT, TEST_PRICE, 10, 1};
  auto [accepted, trades] = engine.execute(INSTRUMENT_ID, &order);
  cleanupTrades(trades);

  const Instrument otherInstrument = (INSTRUMENT_ID + 1) % INSTRUMENT_REGISTRY_SIZE;
  auto [rejected, unexpected] = engine.cancel(otherInstrument, order.orderId);
  expect(rejected.status == OrderStatus::REJECTED && unexpected == nullptr,
         "Wrong instrument cancel: rejected");

  auto [cancelled, original] = engine.cancel(INSTRUMENT_ID, order.orderId);
  expect(cancelled.status == OrderStatus::CANCELLED && original == &order,
         "Wrong instrument cancel: original still live");
}

static void testInvalidReplaceKeepsOriginal() {
  MatchingEngine engine;
  Order order{1, Side::BUY, OrderType::LIMIT, TEST_PRICE, 10, 1};
  auto [accepted, initialTrades] = engine.execute(INSTRUMENT_ID, &order);
  cleanupTrades(initialTrades);

  auto [rejected, trades] = engine.modify(
      INSTRUMENT_ID, order.orderId, 2 * MAX_PRICE_RANGE + 1, 15);
  expect(rejected.status == OrderStatus::REJECTED,
         "Invalid replace: rejected");
  cleanupTrades(trades);

  auto [cancelled, original] = engine.cancel(INSTRUMENT_ID, order.orderId);
  expect(cancelled.status == OrderStatus::CANCELLED && original == &order,
         "Invalid replace: original still live");
  expect(order.price == TEST_PRICE && order.remQuantity == 10,
         "Invalid replace: original terms preserved");
}

static void testWarmUp() {
  MatchingEngine engine;
  constexpr Instrument other = 1;
  engine.warmUp({INSTRUMENT_ID, other}, 64);
  engine.warmUp({other}, 32);

  bool rejected = false;
  try {
    engine.warmUp({INSTRUMENT_REGISTRY_SIZE}, 64);
  } catch (const std::out_of_range &) {
    rejected = true;
  }
  expect(rejected, "Warmup rejects invalid instrument IDs");

  Order buy{1, Side::BUY, OrderType::LIMIT, TEST_PRICE, 1, 0};
  auto [resting, addTrades] = engine.execute(INSTRUMENT_ID, &buy);
  expect(resting.status == OrderStatus::ACCEPTED, "Warm book accepts first limit order");
  cleanupTrades(addTrades);

  Order sell{2, Side::SELL, OrderType::MARKET, 0, 1, 0};
  auto [empty, emptyTrades] = engine.execute(other, &sell);
  expect(empty.status == OrderStatus::REJECTED && actualTradeCount(emptyTrades) == 0,
         "Other warmed book starts empty");
  cleanupTrades(emptyTrades);

  auto [filled, fillTrades] = engine.execute(INSTRUMENT_ID, &sell);
  expect(filled.status == OrderStatus::FILLED && actualTradeCount(fillTrades) == 1,
         "Warmup preserves matching on the correct book");
  cleanupTrades(fillTrades);
}

static void testLtpSession() {
  namespace fs = std::filesystem;
  const auto directory = fs::temp_directory_path() /
      ("simx-ltp-test-" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directory(directory);

  try {
    std::ofstream seed(directory / "ltp_seed.csv");
    seed << "symbol,price\n";
    for (size_t i = 0; i < INSTRUMENT_REGISTRY.size(); ++i) {
      const auto price = i + 1 == INSTRUMENT_REGISTRY.size() ? 0 : 1000 + i;
      seed << INSTRUMENT_REGISTRY[i] << ',' << price << '\n';
    }
    seed.close();

    const auto allPricesZero = [](const MatchingEngine &engine) {
      for (Instrument symbol = 0; symbol < INSTRUMENT_REGISTRY_SIZE; ++symbol) {
        if (engine.lastTradedPrice(symbol) != 0) {
          return false;
        }
      }
      return true;
    };

    const auto emptyDirectory = directory / "new-data";
    MatchingEngine fresh(emptyDirectory);
    expect(allPricesZero(fresh), "LTP: missing files initialize all instruments to zero");

    fs::create_directory(emptyDirectory);
    fs::create_symlink("missing.csv", emptyDirectory / "ltp_latest.csv");
    MatchingEngine missingSnapshot(emptyDirectory);
    expect(allPricesZero(missingSnapshot), "LTP: missing snapshot target uses zero prices");

    std::ofstream headerOnly(emptyDirectory / "ltp_seed.csv");
    headerOnly << "symbol,price\n";
    headerOnly.close();
    MatchingEngine noRows(emptyDirectory);
    expect(allPricesZero(noRows), "LTP: header-only file uses zero prices");

    fs::create_symlink("missing.csv", directory / "ltp_latest.csv");
    MatchingEngine engine(directory);
    engine.warmUp({0, 1}, 16);
    expect(engine.lastTradedPrice(0) == 1000 && engine.lastTradedPrice(1) == 1001,
           "LTP: falls back to the seed when the latest snapshot is absent");

    Order ask1{1, Side::SELL, OrderType::LIMIT, 1010, 1, 0};
    Order ask2{2, Side::SELL, OrderType::LIMIT, 1020, 1, 0};
    auto [first, firstTrades] = engine.execute(0, &ask1);
    auto [second, secondTrades] = engine.execute(0, &ask2);
    cleanupTrades(firstTrades);
    cleanupTrades(secondTrades);
    expect(engine.lastTradedPrice(0) == 1000, "LTP: resting orders retain opening LTP");

    Order buy{3, Side::BUY, OrderType::MARKET, 0, 3, 0};
    auto [fill, trades] = engine.execute(0, &buy);
    expect(fill.status == OrderStatus::PARTIALLY_FILLED && actualTradeCount(trades) == 2,
           "LTP: market order sweeps two prices");
    cleanupTrades(trades);
    expect(engine.lastTradedPrice(0) == 1020, "LTP: last execution price wins");
    expect(engine.lastTradedPrice(1) == 1001, "LTP: idle instrument carries forward");

    const auto firstDay = engine.saveClosingPrices(directory, "20261212");
    expect(firstDay.filename() == "20261212.csv" &&
               fs::read_symlink(directory / "ltp_latest.csv") == firstDay.filename(),
           "LTP: latest points to the dated snapshot");

    MatchingEngine nextDay(directory);
    expect(nextDay.lastTradedPrice(0) == 1020 && nextDay.lastTradedPrice(1) == 1001,
           "LTP: restart prefers latest over seed");
    const auto secondDay = nextDay.saveClosingPrices(directory, "20261213");
    expect(fs::exists(firstDay) &&
               fs::read_symlink(directory / "ltp_latest.csv") == secondDay.filename(),
           "LTP: next close preserves the previous snapshot");

    fs::remove(directory / "ltp_latest.csv");
    std::ofstream incomplete(directory / "ltp_latest.csv");
    incomplete << "symbol,price\nALPHA,1020\n";
    incomplete.close();
    MatchingEngine partial(directory);
    expect(partial.lastTradedPrice(0) == 1020, "LTP: keeps the supplied price");
    expect(partial.lastTradedPrice(1) == 0, "LTP: missing instrument opens at zero");

    std::ofstream malformed(directory / "ltp_latest.csv");
    malformed << "symbol,price\nALPHA,invalid\n";
    malformed.close();
    bool rejected = false;
    try {
      MatchingEngine invalid(directory);
    } catch (const std::runtime_error &) {
      rejected = true;
    }
    expect(rejected, "LTP: malformed price fails startup");
  } catch (const std::exception &error) {
    fail("LTP session", error.what());
  }

  fs::remove_all(directory);
}

// ============================================================
// Main
// ============================================================

int main() {
  std::cout << "\n";
  std::cout << "========================================\n";
  std::cout << "       SIMX MATCHING ENGINE TEST        \n";
  std::cout << "========================================\n\n";

  testEmptyBook();
  testExactPriceMatch();
  testNoPriceCross();
  testBuyCrossesAsk();
  testSellCrossesBid();

  testIncomingOrderLarger();
  testRestingOrderLarger();

  testFIFO();
  testPricePriority();

  testMarketConsumesMultipleLevels();
  testMarketEmptyBook();
  testMarketPartialFill();

  testCancelExisting();
  testCancelNonexistent();
  testDoubleCancel();
  testCancelAfterPartialFill();

  testModifyQuantity();
  testModifyPrice();
  testModifyIntoMatch();
  testModifyNonexistent();

  testDuplicateOrderId();
  testStateAfterFullFill();
  testStateAfterPartialFill();

  testTradeIDsIncrease();

  testRepeatedMatching();
  testLargeQuantity();

  testValidInstrumentRouting();
  testWrongInstrumentCancel();
  testInvalidReplaceKeepsOriginal();
  testWarmUp();
  testLtpSession();

  std::cout << "\n========================================\n";
  std::cout << "TEST SUMMARY\n";
  std::cout << "========================================\n";
  std::cout << "Tests passed : " << testsPassed << "\n";
  std::cout << "Tests failed : " << testsFailed << "\n";
  std::cout << "========================================\n";

  if (testsFailed == 0)
    std::cout << "ALL TESTS PASSED\n";
  else
    std::cout << "SOME TESTS FAILED\n";

  return testsFailed == 0 ? 0 : 1;
}