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
  std::vector<Trade> trades;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 10);

  const auto response = engine.execute(INSTRUMENT_ID, buy, trades);

  expect(response.status == OrderStatus::ACCEPTED, "Empty book: accepted");
  expect(response.filledQuantity == 0, "Empty book: zero filled");
  expect(response.remainingQuantity == 10, "Empty book: quantity remains");
  expect(trades.empty(), "Empty book: no trades");

}

static void testExactPriceMatch() {
  MatchingEngine engine;
  std::vector<Trade> trades;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 10, 1);
  engine.execute(INSTRUMENT_ID, buy, trades);

  Order *sell = limitOrder(2, Side::SELL, TEST_PRICE, 10, 2);
  const auto beforeMatch = nowNano();
  const auto response = engine.execute(INSTRUMENT_ID, sell, trades);
  const auto afterMatch = nowNano();

  expect(response.status == OrderStatus::FILLED, "Exact match: filled");
  expect(response.filledQuantity == 10, "Exact match: filled quantity");
  expect(response.remainingQuantity == 0, "Exact match: no remaining");
  expect(trades.size() == 1, "Exact match: one trade");
  expect(beforeMatch <= response.ts && response.ts <= afterMatch,
         "Exact match: response timestamp is epoch nanoseconds");

  if (trades.size() == 1) {
    expect(trades[0].buyOrderId == 1, "Exact match: buy ID");
    expect(trades[0].sellOrderId == 2, "Exact match: sell ID");
    expect(trades[0].price == TEST_PRICE, "Exact match: price");
    expect(trades[0].quantity == 10, "Exact match: quantity");
    expect(beforeMatch <= trades[0].ts && trades[0].ts <= afterMatch,
           "Exact match: trade timestamp is epoch nanoseconds");
  }

  delete buy;
  delete sell;
}

static void testNoPriceCross() {
  MatchingEngine engine;
  std::vector<Trade> trades;
  Order *buy = limitOrder(1, Side::BUY, BID_1, 10, 1);
  engine.execute(INSTRUMENT_ID, buy, trades);

  Order *sell = limitOrder(2, Side::SELL, ASK_1, 10, 2);
  const auto response = engine.execute(INSTRUMENT_ID, sell, trades);

  expect(response.status == OrderStatus::ACCEPTED, "No cross: accepted");
  expect(response.filledQuantity == 0, "No cross: zero filled");
  expect(response.remainingQuantity == 10, "No cross: quantity remains");
  expect(trades.empty(), "No cross: no trade");

}

static void testBuyCrossesAsk() {
  MatchingEngine engine;
  std::vector<Trade> trades;
  Order *sell = limitOrder(1, Side::SELL, TEST_PRICE, 10, 1);
  engine.execute(INSTRUMENT_ID, sell, trades);

  Order *buy = limitOrder(2, Side::BUY, TEST_PRICE + 1, 10, 2);
  const auto response = engine.execute(INSTRUMENT_ID, buy, trades);

  expect(response.status == OrderStatus::FILLED, "Buy crosses ask: filled");
  expect(trades.size() == 1, "Buy crosses ask: one trade");

  if (trades.size() == 1) {
    expect(trades[0].price == TEST_PRICE,
           "Buy crosses ask: resting ask price");
    expect(trades[0].quantity == 10, "Buy crosses ask: quantity");
  }

  delete sell;
  delete buy;
}

static void testSellCrossesBid() {
  MatchingEngine engine;
  std::vector<Trade> trades;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 10, 1);
  engine.execute(INSTRUMENT_ID, buy, trades);

  Order *sell = limitOrder(2, Side::SELL, TEST_PRICE - 1, 10, 2);
  const auto response = engine.execute(INSTRUMENT_ID, sell, trades);

  expect(response.status == OrderStatus::FILLED, "Sell crosses bid: filled");
  expect(trades.size() == 1, "Sell crosses bid: one trade");

  if (trades.size() == 1) {
    expect(trades[0].price == TEST_PRICE,
           "Sell crosses bid: resting bid price");
    expect(trades[0].quantity == 10, "Sell crosses bid: quantity");
  }

  delete buy;
  delete sell;
}

// ============================================================
// Partial fills
// ============================================================

static void testIncomingOrderLarger() {
  MatchingEngine engine;
  std::vector<Trade> trades;
  Order *sell = limitOrder(1, Side::SELL, TEST_PRICE, 10, 1);
  engine.execute(INSTRUMENT_ID, sell, trades);

  Order *buy = limitOrder(2, Side::BUY, TEST_PRICE, 25, 2);
  const auto response = engine.execute(INSTRUMENT_ID, buy, trades);

  expect(response.status == OrderStatus::PARTIALLY_FILLED,
         "Partial incoming: status");
  expect(response.filledQuantity == 10, "Partial incoming: filled quantity");
  expect(response.remainingQuantity == 15,
         "Partial incoming: remaining quantity");
  expect(trades.size() == 1, "Partial incoming: one trade");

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
  std::vector<Trade> trades;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 25, 1);
  engine.execute(INSTRUMENT_ID, buy, trades);

  Order *sell = limitOrder(2, Side::SELL, TEST_PRICE, 10, 2);
  const auto response = engine.execute(INSTRUMENT_ID, sell, trades);

  expect(response.status == OrderStatus::FILLED,
         "Partial resting: incoming filled");
  expect(response.filledQuantity == 10, "Partial resting: filled quantity");
  expect(response.remainingQuantity == 0, "Partial resting: no remaining");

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
  std::vector<Trade> trades;
  Order *buy1 = limitOrder(1, Side::BUY, TEST_PRICE, 10, 1);
  Order *buy2 = limitOrder(2, Side::BUY, TEST_PRICE, 10, 2);

  engine.execute(INSTRUMENT_ID, buy1, trades);
  engine.execute(INSTRUMENT_ID, buy2, trades);

  Order *sell = limitOrder(3, Side::SELL, TEST_PRICE, 10, 3);
  const auto response = engine.execute(INSTRUMENT_ID, sell, trades);

  expect(response.status == OrderStatus::FILLED, "FIFO: incoming filled");
  expect(trades.size() == 1, "FIFO: one trade");

  if (trades.size() == 1)
    expect(trades[0].buyOrderId == 1, "FIFO: oldest order first");

  delete sell;

  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 2);
  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "FIFO: second order remains");
  delete cancelled;
}

static void testPricePriority() {
  MatchingEngine engine;
  std::vector<Trade> trades;
  Order *low = limitOrder(1, Side::BUY, BID_1, 10, 1);
  Order *high = limitOrder(2, Side::BUY, TEST_PRICE, 10, 2);

  engine.execute(INSTRUMENT_ID, low, trades);
  engine.execute(INSTRUMENT_ID, high, trades);

  Order *sell = limitOrder(3, Side::SELL, BID_1, 10, 3);
  const auto response = engine.execute(INSTRUMENT_ID, sell, trades);

  expect(response.status == OrderStatus::FILLED,
         "Price priority: incoming filled");
  expect(trades.size() == 1, "Price priority: one trade");

  if (trades.size() == 1) {
    expect(trades[0].buyOrderId == 2, "Price priority: best bid first");
    expect(trades[0].price == TEST_PRICE,
           "Price priority: best bid execution");
  }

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
  std::vector<Trade> trades;

  Order *sell1 = limitOrder(1, Side::SELL, ASK_1, 10, 1);
  Order *sell2 = limitOrder(2, Side::SELL, ASK_2, 20, 2);
  Order *sell3 = limitOrder(3, Side::SELL, ASK_3, 30, 3);

  engine.execute(INSTRUMENT_ID, sell1, trades);
  engine.execute(INSTRUMENT_ID, sell2, trades);
  engine.execute(INSTRUMENT_ID, sell3, trades);

  Order *buy = marketOrder(4, Side::BUY, 45, 4);
  const auto response = engine.execute(INSTRUMENT_ID, buy, trades);

  expect(response.status == OrderStatus::FILLED, "Market multi-level: filled");
  expect(response.filledQuantity == 45, "Market multi-level: quantity");
  expect(response.remainingQuantity == 0, "Market multi-level: no remaining");
  expect(trades.size() == 3, "Market multi-level: three trades");

  if (trades.size() == 3) {
    expect(trades[0].price == ASK_1 && trades[0].quantity == 10,
           "Market multi-level: first level");
    expect(trades[1].price == ASK_2 && trades[1].quantity == 20,
           "Market multi-level: second level");
    expect(trades[2].price == ASK_3 && trades[2].quantity == 15,
           "Market multi-level: third level");
  }

  delete buy;

  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 3);
  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Market multi-level: residual ask remains");
  delete cancelled;
}

static void testMarketEmptyBook() {
  MatchingEngine engine;
  std::vector<Trade> trades;
  Order *buy = marketOrder(1, Side::BUY, 10);

  const auto response = engine.execute(INSTRUMENT_ID, buy, trades);

  expect(response.status == OrderStatus::REJECTED, "Market empty: rejected");
  expect(response.filledQuantity == 0, "Market empty: zero filled");
  expect(response.remainingQuantity == 10, "Market empty: quantity remains");
  expect(trades.empty(), "Market empty: no trades");

  delete buy;
}

static void testMarketPartialFill() {
  MatchingEngine engine;
  std::vector<Trade> trades;
  Order *sell = limitOrder(1, Side::SELL, TEST_PRICE, 5, 1);
  engine.execute(INSTRUMENT_ID, sell, trades);

  Order *buy = marketOrder(2, Side::BUY, 10, 2);
  const auto response = engine.execute(INSTRUMENT_ID, buy, trades);

  expect(response.status == OrderStatus::PARTIALLY_FILLED,
         "Market partial: status");
  expect(response.filledQuantity == 5, "Market partial: filled");
  expect(response.remainingQuantity == 5, "Market partial: remaining");
  expect(trades.size() == 1, "Market partial: one trade");

  delete sell;
  delete buy;
}

// ============================================================
// Cancel lifecycle
// ============================================================

static void testCancelExisting() {
  MatchingEngine engine;
  std::vector<Trade> trades;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 10);
  engine.execute(INSTRUMENT_ID, buy, trades);

  auto [response, cancelled] = engine.cancel(INSTRUMENT_ID, 1);

  expect(response.status == OrderStatus::CANCELLED, "Cancel: existing order");
  expect(response.filledQuantity == 0, "Cancel: filled quantity");
  expect(response.remainingQuantity == 10, "Cancel: remaining quantity");
  expect(cancelled != nullptr, "Cancel: returns order");

  delete cancelled;
}

static void testCancelNonexistent() {
  MatchingEngine engine;
  std::vector<Trade> trades;
  auto [response, cancelled] = engine.cancel(INSTRUMENT_ID, 999999);

  expect(response.status == OrderStatus::REJECTED,
         "Cancel nonexistent: rejected");
  expect(cancelled == nullptr, "Cancel nonexistent: null order");
}

static void testDoubleCancel() {
  MatchingEngine engine;
  std::vector<Trade> trades;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 10);
  engine.execute(INSTRUMENT_ID, buy, trades);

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
  std::vector<Trade> trades;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 20);
  engine.execute(INSTRUMENT_ID, buy, trades);

  Order *sell = limitOrder(2, Side::SELL, TEST_PRICE, 5);
  const auto sellResponse = engine.execute(INSTRUMENT_ID, sell, trades);

  expect(sellResponse.status == OrderStatus::FILLED,
         "Cancel after partial: incoming filled");
  expect(trades.size() == 1, "Cancel after partial: one trade");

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
  std::vector<Trade> trades;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 20);
  engine.execute(INSTRUMENT_ID, buy, trades);

  const auto response = engine.modify(INSTRUMENT_ID, 1, TEST_PRICE, 10, trades);

  expect(response.status != OrderStatus::REJECTED, "Modify quantity: accepted");
  expect(trades.empty(), "Modify quantity: no trade");


  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 1);

  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Modify quantity: remains active");
  expect(cancelResponse.remainingQuantity == 10,
         "Modify quantity: quantity updated");

  delete cancelled;
}

static void testModifyPrice() {
  MatchingEngine engine;
  std::vector<Trade> trades;
  Order *buy = limitOrder(1, Side::BUY, BID_2, 10);
  engine.execute(INSTRUMENT_ID, buy, trades);

  const auto response = engine.modify(INSTRUMENT_ID, 1, BID_1, 10, trades);

  expect(response.status != OrderStatus::REJECTED, "Modify price: accepted");
  expect(trades.empty(), "Modify price: no trade");


  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 1);

  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Modify price: remains active");

  delete cancelled;
}

static void testModifyIntoMatch() {
  MatchingEngine engine;
  std::vector<Trade> trades;
  Order *sell = limitOrder(1, Side::SELL, TEST_PRICE, 10);
  engine.execute(INSTRUMENT_ID, sell, trades);

  Order *buy = limitOrder(2, Side::BUY, BID_2, 10);
  engine.execute(INSTRUMENT_ID, buy, trades);

  const auto response = engine.modify(INSTRUMENT_ID, 2, TEST_PRICE, 10, trades);

  expect(response.status == OrderStatus::FILLED, "Modify into match: filled");
  expect(response.filledQuantity == 10, "Modify into match: quantity");
  expect(trades.size() == 1, "Modify into match: one trade");

  if (trades.size() == 1) {
    expect(trades[0].buyOrderId == 2, "Modify into match: buy ID");
    expect(trades[0].sellOrderId == 1, "Modify into match: sell ID");
    expect(trades[0].price == TEST_PRICE, "Modify into match: price");
  }

  delete sell;
  delete buy;
}

static void testModifyNonexistent() {
  MatchingEngine engine;
  std::vector<Trade> trades;

  const auto response = engine.modify(INSTRUMENT_ID, 999999, TEST_PRICE, 10, trades);

  expect(response.status == OrderStatus::REJECTED,
         "Modify nonexistent: rejected");
  expect(trades.empty(), "Modify nonexistent: no trades");

}

// ============================================================
// Order index / state consistency
// ============================================================

static void testDuplicateOrderId() {
  MatchingEngine engine;
  std::vector<Trade> trades;

  Order *first = limitOrder(1, Side::BUY, TEST_PRICE, 10, 1);
  const auto firstResponse = engine.execute(INSTRUMENT_ID, first, trades);

  expect(firstResponse.status == OrderStatus::ACCEPTED,
         "Duplicate ID: first accepted");

  Order *duplicate = limitOrder(1, Side::SELL, TEST_PRICE, 10, 2);
  const auto secondResponse = engine.execute(INSTRUMENT_ID, duplicate, trades);

  expect(secondResponse.status == OrderStatus::REJECTED,
         "Duplicate ID: second rejected");
  expect(trades.empty(), "Duplicate ID: no trade");

  delete duplicate;

  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 1);

  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Duplicate ID: original remains valid");
  delete cancelled;
}

static void testStateAfterFullFill() {
  MatchingEngine engine;
  std::vector<Trade> trades;

  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 10);
  engine.execute(INSTRUMENT_ID, buy, trades);

  Order *sell = limitOrder(2, Side::SELL, TEST_PRICE, 10);
  const auto response = engine.execute(INSTRUMENT_ID, sell, trades);

  expect(response.status == OrderStatus::FILLED,
         "Full fill state: incoming filled");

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
  std::vector<Trade> trades;

  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 20);
  engine.execute(INSTRUMENT_ID, buy, trades);

  Order *sell = limitOrder(2, Side::SELL, TEST_PRICE, 5);
  const auto response = engine.execute(INSTRUMENT_ID, sell, trades);

  expect(response.status == OrderStatus::FILLED,
         "Partial state: incoming filled");
  expect(response.filledQuantity == 5, "Partial state: filled quantity");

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
  std::vector<Trade> trades;

  Order *buy1 = limitOrder(1, Side::BUY, TEST_PRICE, 10, 1);
  engine.execute(INSTRUMENT_ID, buy1, trades);

  Order *sell1 = limitOrder(2, Side::SELL, TEST_PRICE, 10, 2);
  const auto r1 = engine.execute(INSTRUMENT_ID, sell1, trades);

  expect(trades.size() == 1, "Trade IDs: first trade exists");

  uint64_t firstTradeId = trades.empty() ? 0 : trades[0].tradeId;

  delete buy1;
  delete sell1;

  Order *buy2 = limitOrder(3, Side::BUY, TEST_PRICE, 10, 3);
  engine.execute(INSTRUMENT_ID, buy2, trades);

  Order *sell2 = limitOrder(4, Side::SELL, TEST_PRICE, 10, 4);
  const auto r2 = engine.execute(INSTRUMENT_ID, sell2, trades);

  expect(trades.size() == 1, "Trade IDs: second trade exists");

  if (!trades.empty()) {
    expect(trades[0].tradeId > firstTradeId,
           "Trade IDs: strictly increasing");
  }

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
  std::vector<Trade> trades;
  constexpr uint64_t N = 10000;
  bool allPassed = true;

  for (uint64_t i = 0; i < N; ++i) {
    const uint64_t buyId = 2 * i + 1;
    const uint64_t sellId = 2 * i + 2;

    Order *buy = limitOrder(buyId, Side::BUY, TEST_PRICE, 1, i * 2);
    const auto buyResponse = engine.execute(INSTRUMENT_ID, buy, trades);

    if (buyResponse.status != OrderStatus::ACCEPTED ||
        !trades.empty()) {
      allPassed = false;
    }

    Order *sell = limitOrder(sellId, Side::SELL, TEST_PRICE, 1, i * 2 + 1);
    const auto sellResponse = engine.execute(INSTRUMENT_ID, sell, trades);

    if (sellResponse.status != OrderStatus::FILLED ||
        sellResponse.filledQuantity != 1 ||
        sellResponse.remainingQuantity != 0 ||
        trades.size() != 1) {
      allPassed = false;
    }

    delete buy;
    delete sell;
  }

  expect(allPassed, "Repeated matching: 10,000 matches");
}

static void testLargeQuantity() {
  MatchingEngine engine;
  std::vector<Trade> trades;
  constexpr uint64_t QTY = 1'000'000'000ULL;

  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, QTY);
  const auto response = engine.execute(INSTRUMENT_ID, buy, trades);

  expect(response.status == OrderStatus::ACCEPTED, "Large quantity: accepted");
  expect(response.filledQuantity == 0, "Large quantity: zero filled");
  expect(response.remainingQuantity == QTY, "Large quantity: no overflow");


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
  std::vector<Trade> trades;
  Order *buy = limitOrder(1, Side::BUY, TEST_PRICE, 10);

  const auto response = engine.execute(INSTRUMENT_ID, buy, trades);

  expect(response.status == OrderStatus::ACCEPTED,
         "Instrument routing: valid instrument");


  auto [cancelResponse, cancelled] = engine.cancel(INSTRUMENT_ID, 1);

  expect(cancelResponse.status == OrderStatus::CANCELLED,
         "Instrument routing: order on expected book");

  delete cancelled;
}

static void testWrongInstrumentCancel() {
  MatchingEngine engine;
  std::vector<Trade> trades;
  Order order{1, Side::BUY, OrderType::LIMIT, TEST_PRICE, 10, 1};
  engine.execute(INSTRUMENT_ID, &order, trades);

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
  std::vector<Trade> trades;
  Order order{1, Side::BUY, OrderType::LIMIT, TEST_PRICE, 10, 1};
  engine.execute(INSTRUMENT_ID, &order, trades);

  const auto rejected = engine.modify(
      INSTRUMENT_ID, order.orderId, 2 * MAX_PRICE_RANGE + 1, 15, trades);
  expect(rejected.status == OrderStatus::REJECTED,
         "Invalid replace: rejected");

  auto [cancelled, original] = engine.cancel(INSTRUMENT_ID, order.orderId);
  expect(cancelled.status == OrderStatus::CANCELLED && original == &order,
         "Invalid replace: original still live");
  expect(order.price == TEST_PRICE && order.remQuantity == 10,
         "Invalid replace: original terms preserved");
}

static void testWarmUp() {
  MatchingEngine engine;
  std::vector<Trade> trades;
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
  const auto resting = engine.execute(INSTRUMENT_ID, &buy, trades);
  expect(resting.status == OrderStatus::ACCEPTED, "Warm book accepts first limit order");

  Order sell{2, Side::SELL, OrderType::MARKET, 0, 1, 0};
  const auto empty = engine.execute(other, &sell, trades);
  expect(empty.status == OrderStatus::REJECTED && trades.empty(),
         "Other warmed book starts empty");

  const auto filled = engine.execute(INSTRUMENT_ID, &sell, trades);
  expect(filled.status == OrderStatus::FILLED && trades.size() == 1,
         "Warmup preserves matching on the correct book");
}

static void testPooledNodeReuse() {
  MatchingEngine engine;
  engine.warmUp({0, 1}, 8);
  std::vector<Trade> trades;
  trades.reserve(1);

  Order first{1, Side::SELL, OrderType::LIMIT, ASK_1, 1, 0};
  const auto opened = engine.execute(0, &first, trades);
  const auto [cancelled, order] = engine.cancel(0, first.orderId);
  expect(opened.status == OrderStatus::ACCEPTED &&
             cancelled.status == OrderStatus::CANCELLED && order == &first,
         "Pooled nodes retire when the final order at a level is cancelled");

  Order reused{1, Side::BUY, OrderType::LIMIT, BID_1, 1, 0};
  const auto accepted = engine.execute(1, &reused, trades);
  Order sweep{2, Side::SELL, OrderType::MARKET, 0, 1, 0};
  const auto wrongBook = engine.execute(0, &sweep, trades);
  expect(accepted.status == OrderStatus::ACCEPTED &&
             wrongBook.status == OrderStatus::REJECTED && trades.empty(),
         "Reused nodes keep instruments isolated");

  const auto fill = engine.execute(1, &sweep, trades);
  const auto [missing, removed] = engine.cancel(1, reused.orderId);
  expect(fill.status == OrderStatus::FILLED && trades.size() == 1 &&
             trades.front().buyOrderId == reused.orderId &&
             missing.status == OrderStatus::REJECTED && removed == nullptr,
         "Reused index entry is removed when the order fills");
}

static void testTradeBufferReuse() {
  constexpr size_t reservedFills = 16;
  std::vector<Order> makers;
  MatchingEngine engine;
  std::vector<Trade> trades;
  trades.reserve(reservedFills);
  const auto reservedCapacity = trades.capacity();
  makers.reserve(reservedCapacity + 1);

  uint64_t id = 1;
  for (const size_t fillCount : {reservedFills, reservedCapacity + 1}) {
    for (size_t level = 0; level < fillCount; ++level) {
      makers.emplace_back(id++, Side::SELL, OrderType::LIMIT, ASK_1 + level, 1, 0);
      engine.execute(INSTRUMENT_ID, &makers.back(), trades);
    }
    Order sweep{id++, Side::BUY, OrderType::MARKET, 0, fillCount, 0};
    const auto response = engine.execute(INSTRUMENT_ID, &sweep, trades);
    expect(response.status == OrderStatus::FILLED && trades.size() == fillCount,
           "Trade buffer returns every fill even beyond its reservation");
    expect(!trades.empty() && trades.front().price == ASK_1 &&
               trades.back().price == ASK_1 + fillCount - 1,
           "Trade buffer preserves execution order");
    if (fillCount == reservedFills) {
      expect(trades.capacity() == reservedCapacity, "Reserved sweep keeps trade buffer capacity");
    }

    const auto capacityAfterSweep = trades.capacity();
    if (fillCount == reservedFills) {
      const auto rejected = engine.modify(INSTRUMENT_ID, 0, TEST_PRICE, 1, trades);
      expect(rejected.status == OrderStatus::REJECTED && trades.empty() &&
                 trades.capacity() == capacityAfterSweep,
             "Rejected replace clears fills and retains trade buffer capacity");
    } else {
      Order next{id++, Side::BUY, OrderType::MARKET, 0, 1, 0};
      const auto rejected = engine.execute(INSTRUMENT_ID, &next, trades);
      expect(rejected.status == OrderStatus::REJECTED && trades.empty() &&
                 trades.capacity() == capacityAfterSweep,
             "Rejected new order clears fills and retains trade buffer capacity");
    }
    makers.clear();
  }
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
    std::vector<Trade> trades;
    engine.warmUp({0, 1}, 16);
    expect(engine.lastTradedPrice(0) == 1000 && engine.lastTradedPrice(1) == 1001,
           "LTP: falls back to the seed when the latest snapshot is absent");

    Order ask1{1, Side::SELL, OrderType::LIMIT, 1010, 1, 0};
    Order ask2{2, Side::SELL, OrderType::LIMIT, 1020, 1, 0};
    engine.execute(0, &ask1, trades);
    engine.execute(0, &ask2, trades);
    expect(engine.lastTradedPrice(0) == 1000, "LTP: resting orders retain opening LTP");

    Order buy{3, Side::BUY, OrderType::MARKET, 0, 3, 0};
    const auto fill = engine.execute(0, &buy, trades);
    expect(fill.status == OrderStatus::PARTIALLY_FILLED && trades.size() == 2,
           "LTP: market order sweeps two prices");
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

static void testTickGrid() {
  MatchingEngine engine;
  engine.setTickSize(0, 5);
  engine.setTickSize(2, 3);
  engine.warmUp({0, 1, 2}, 8);
  expect(engine.allocatedPriceLevels(0) == 20'001, "Grid: only legal slots allocated");
  expect(engine.allocatedPriceLevels(1) == 100'001, "Grid: unit steps preserve full range");
  expect(engine.allocatedPriceLevels(2) == 33'334, "Grid: upper bound rounds down");

  std::vector<Trade> trades;
  Order offGrid(1, Side::SELL, OrderType::LIMIT, 501, 1, 0);
  Order ask(2, Side::SELL, OrderType::LIMIT, 505, 2, 0);
  Order nextAsk(3, Side::SELL, OrderType::LIMIT, 510, 1, 0);
  Order market(4, Side::BUY, OrderType::MARKET, 0, 3, 0);
  Order otherBook(5, Side::BUY, OrderType::LIMIT, 501, 1, 0);
  Order lastSlot(6, Side::BUY, OrderType::LIMIT, 99'999, 1, 0);
  Order aboveLastSlot(7, Side::BUY, OrderType::LIMIT, 100'000, 1, 0);

  expect(engine.execute(0, &offGrid, trades).status == OrderStatus::REJECTED,
         "Grid: reject off-grid limit");
  expect(engine.execute(0, &ask, trades).status == OrderStatus::ACCEPTED,
         "Grid: accept valid limit");
  expect(engine.execute(0, &nextAsk, trades).status == OrderStatus::ACCEPTED,
         "Grid: accept adjacent slot");
  expect(engine.modify(0, ask.orderId, 506, 1, trades).status == OrderStatus::REJECTED,
         "Grid: reject off-grid replace");
  expect(ask.price == 505 && ask.remQuantity == 2 && engine.bestPrices(0).ask == 505,
         "Grid: rejected replace preserves original price and size");
  expect(engine.execute(0, &market, trades).status == OrderStatus::FILLED,
         "Grid: market order sweeps valid slots");
  expect(trades.size() == 2 && trades[0].price == 505 && trades[1].price == 510 &&
             engine.lastTradedPrice(0) == 510,
         "Grid: trades, best prices and LTP use raw prices");
  expect(engine.execute(1, &otherBook, trades).status == OrderStatus::ACCEPTED,
         "Grid: steps are per instrument");
  expect(engine.execute(2, &lastSlot, trades).status == OrderStatus::ACCEPTED &&
             engine.execute(2, &aboveLastSlot, trades).status == OrderStatus::REJECTED,
         "Grid: reject off-grid maximum");
  expect(engine.cancel(2, lastSlot.orderId).second == &lastSlot &&
             !engine.bestPrices(2).bid,
         "Grid: cancel clears the last compact slot");
  engine.cancel(1, otherBook.orderId);
}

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
  testTickGrid();
  testWarmUp();
  testPooledNodeReuse();
  testTradeBufferReuse();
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