#include "simx/simx.hpp"

#include <cstdint>
#include <iostream>
#include <vector>

static int testsPassed = 0;
static int testsFailed = 0;

#define EXPECT_TRUE(condition)                                                 \
  do {                                                                         \
    if (!(condition)) {                                                        \
      std::cerr << "FAILED: " << #condition << " (" << __FILE__ << ":"         \
                << __LINE__ << ")\n";                                          \
      ++testsFailed;                                                           \
    } else {                                                                   \
      ++testsPassed;                                                           \
    }                                                                          \
  } while (0)

#define EXPECT_EQ(actual, expected)                                            \
  do {                                                                         \
    auto actualValue = (actual);                                               \
    auto expectedValue = (expected);                                           \
    if (actualValue != expectedValue) {                                        \
      std::cerr << "FAILED: " << #actual << " == " << #expected                \
                << " | actual=" << actualValue                                 \
                << ", expected=" << expectedValue << " (" << __FILE__ << ":"   \
                << __LINE__ << ")\n";                                          \
      ++testsFailed;                                                           \
    } else {                                                                   \
      ++testsPassed;                                                           \
    }                                                                          \
  } while (0)

void printTrades(const std::vector<Trade *> &trades) {

  std::cout << "\nTrades: " << trades.size() << "\n";

  for (const auto *trade : trades) {

    if (trade == nullptr) {
      std::cout << "  [INCOMPLETE ORDER]\n";
      continue;
    }

    std::cout << "  TradeID=" << trade->tradeId << " BUY=" << trade->buyOrderId
              << " SELL=" << trade->sellOrderId << " PRICE=" << trade->price
              << " QTY=" << trade->quantity << "\n";
  }
}

void cleanupTrades(std::vector<Trade *> &trades) {

  for (auto *trade : trades) {
    delete trade;
  }

  trades.clear();
}

// ============================================================
// 1. LIMIT order with empty book
//
// Should simply rest in the book.
// ============================================================

void test_limit_order_empty_book() {

  std::cout << "\n========== TEST 1: LIMIT ORDER EMPTY BOOK ==========\n";

  MatchingEngine engine;

  auto *buy = new Order(1, Side::BUY, OrderType::LIMIT, 100, 500, 1);

  auto trades = engine.execute("AAPL", buy);

  printTrades(trades);

  EXPECT_EQ(trades.size(), 1);
  EXPECT_TRUE(trades[0] == nullptr);

  EXPECT_EQ(buy->remQuantity, 500);

  engine.printOrderBook("AAPL");

  cleanupTrades(trades);
}

// ============================================================
// 2. LIMIT BUY + LIMIT SELL
//
// SELL rests first.
// BUY crosses it.
// ============================================================

void test_limit_buy_matches_sell() {

  std::cout << "\n========== TEST 2: LIMIT BUY MATCHES SELL ==========\n";

  MatchingEngine engine;

  auto *sell = new Order(1, Side::SELL, OrderType::LIMIT, 100, 100, 1);

  auto *buy = new Order(2, Side::BUY, OrderType::LIMIT, 101, 100, 2);

  // First order enters through execute()
  auto sellTrades = engine.execute("AAPL", sell);

  EXPECT_EQ(sellTrades.size(), 1);
  EXPECT_TRUE(sellTrades[0] == nullptr);

  cleanupTrades(sellTrades);

  // Second order should match
  auto buyTrades = engine.execute("AAPL", buy);

  printTrades(buyTrades);

  EXPECT_EQ(buyTrades.size(), 1);

  EXPECT_EQ(buyTrades[0]->buyOrderId, 2);
  EXPECT_EQ(buyTrades[0]->sellOrderId, 1);
  EXPECT_EQ(buyTrades[0]->price, 100);
  EXPECT_EQ(buyTrades[0]->quantity, 100);

  EXPECT_EQ(buy->remQuantity, 0);
  EXPECT_EQ(sell->remQuantity, 0);

  cleanupTrades(buyTrades);
}

// ============================================================
// 3. LIMIT SELL + LIMIT BUY exact price
// ============================================================

void test_exact_price_match() {

  std::cout << "\n========== TEST 3: EXACT PRICE MATCH ==========\n";

  MatchingEngine engine;

  auto *buy = new Order(1, Side::BUY, OrderType::LIMIT, 100, 100, 1);

  auto *sell = new Order(2, Side::SELL, OrderType::LIMIT, 100, 100, 2);

  auto buyTrades = engine.execute("AAPL", buy);

  EXPECT_EQ(buyTrades.size(), 1);
  EXPECT_TRUE(buyTrades[0] == nullptr);

  cleanupTrades(buyTrades);

  auto sellTrades = engine.execute("AAPL", sell);

  printTrades(sellTrades);

  EXPECT_EQ(sellTrades.size(), 1);

  EXPECT_EQ(sellTrades[0]->buyOrderId, 1);
  EXPECT_EQ(sellTrades[0]->sellOrderId, 2);
  EXPECT_EQ(sellTrades[0]->price, 100);
  EXPECT_EQ(sellTrades[0]->quantity, 100);

  EXPECT_EQ(buy->remQuantity, 0);
  EXPECT_EQ(sell->remQuantity, 0);

  cleanupTrades(sellTrades);
}

// ============================================================
// 4. LIMIT BUY does not cross
//
// ASK = 101
// BUY = 100
//
// BUY should rest.
// ============================================================

void test_limit_buy_does_not_cross() {

  std::cout << "\n========== TEST 4: LIMIT BUY DOES NOT CROSS ==========\n";

  MatchingEngine engine;

  auto *sell = new Order(1, Side::SELL, OrderType::LIMIT, 101, 100, 1);

  auto *buy = new Order(2, Side::BUY, OrderType::LIMIT, 100, 100, 2);

  engine.execute("AAPL", sell);

  auto trades = engine.execute("AAPL", buy);

  printTrades(trades);

  EXPECT_EQ(trades.size(), 1);
  EXPECT_TRUE(trades[0] == nullptr);

  EXPECT_EQ(buy->remQuantity, 100);
  EXPECT_EQ(sell->remQuantity, 100);

  engine.printOrderBook("AAPL");

  cleanupTrades(trades);
}

// ============================================================
// 5. Partial fill
//
// ASK = 50
// BUY = 100
//
// 50 executes.
// 50 remains.
// ============================================================

void test_partial_buy_fill() {

  std::cout << "\n========== TEST 5: PARTIAL BUY FILL ==========\n";

  MatchingEngine engine;

  auto *sell = new Order(1, Side::SELL, OrderType::LIMIT, 100, 50, 1);

  auto *buy = new Order(2, Side::BUY, OrderType::LIMIT, 101, 100, 2);

  engine.execute("AAPL", sell);

  auto trades = engine.execute("AAPL", buy);

  printTrades(trades);

  EXPECT_EQ(trades.size(), 2);

  EXPECT_EQ(trades[0]->quantity, 50);
  EXPECT_EQ(trades[0]->price, 100);

  EXPECT_TRUE(trades[1] == nullptr);

  EXPECT_EQ(sell->remQuantity, 0);
  EXPECT_EQ(buy->remQuantity, 50);

  engine.printOrderBook("AAPL");

  cleanupTrades(trades);
}

// ============================================================
// 6. Partial fill - incoming SELL
// ============================================================

void test_partial_sell_fill() {

  std::cout << "\n========== TEST 6: PARTIAL SELL FILL ==========\n";

  MatchingEngine engine;

  auto *buy = new Order(1, Side::BUY, OrderType::LIMIT, 100, 50, 1);

  auto *sell = new Order(2, Side::SELL, OrderType::LIMIT, 99, 100, 2);

  engine.execute("AAPL", buy);

  auto trades = engine.execute("AAPL", sell);

  printTrades(trades);

  EXPECT_EQ(trades.size(), 2);

  EXPECT_EQ(trades[0]->quantity, 50);
  EXPECT_EQ(trades[0]->price, 100);

  EXPECT_TRUE(trades[1] == nullptr);

  EXPECT_EQ(buy->remQuantity, 0);
  EXPECT_EQ(sell->remQuantity, 50);

  engine.printOrderBook("AAPL");

  cleanupTrades(trades);
}

// ============================================================
// 7. FIFO at same price
//
// SELL 1 = 50
// SELL 2 = 50
//
// MARKET BUY = 75
//
// Expected:
//
// SELL 1 → 50
// SELL 2 → 25
// ============================================================

void test_fifo() {

  std::cout << "\n========== TEST 7: FIFO ==========\n";

  MatchingEngine engine;

  auto *sell1 = new Order(1, Side::SELL, OrderType::LIMIT, 100, 50, 1);

  auto *sell2 = new Order(2, Side::SELL, OrderType::LIMIT, 100, 50, 2);

  auto *marketBuy = new Order(3, Side::BUY, OrderType::MARKET, 0, 75, 3);

  engine.execute("AAPL", sell1);
  engine.execute("AAPL", sell2);

  auto trades = engine.execute("AAPL", marketBuy);

  printTrades(trades);

  EXPECT_EQ(trades.size(), 2);

  EXPECT_EQ(trades[0]->sellOrderId, 1);
  EXPECT_EQ(trades[0]->quantity, 50);

  EXPECT_EQ(trades[1]->sellOrderId, 2);
  EXPECT_EQ(trades[1]->quantity, 25);

  EXPECT_EQ(sell1->remQuantity, 0);
  EXPECT_EQ(sell2->remQuantity, 25);

  EXPECT_EQ(marketBuy->remQuantity, 0);

  cleanupTrades(trades);
}

// ============================================================
// 8. MARKET BUY across multiple price levels
//
// ASK:
//
// 100 → 30
// 101 → 40
// 102 → 50
//
// MARKET BUY = 100
//
// Expected:
//
// 30 @ 100
// 40 @ 101
// 30 @ 102
// ============================================================

void test_market_buy_multiple_levels() {

  std::cout << "\n========== TEST 8: MARKET BUY MULTIPLE LEVELS ==========\n";

  MatchingEngine engine;

  auto *sell1 = new Order(1, Side::SELL, OrderType::LIMIT, 100, 30, 1);

  auto *sell2 = new Order(2, Side::SELL, OrderType::LIMIT, 101, 40, 2);

  auto *sell3 = new Order(3, Side::SELL, OrderType::LIMIT, 102, 50, 3);

  auto *marketBuy = new Order(4, Side::BUY, OrderType::MARKET, 0, 100, 4);

  engine.execute("AAPL", sell1);
  engine.execute("AAPL", sell2);
  engine.execute("AAPL", sell3);

  auto trades = engine.execute("AAPL", marketBuy);

  printTrades(trades);

  EXPECT_EQ(trades.size(), 3);

  EXPECT_EQ(trades[0]->price, 100);
  EXPECT_EQ(trades[0]->quantity, 30);

  EXPECT_EQ(trades[1]->price, 101);
  EXPECT_EQ(trades[1]->quantity, 40);

  EXPECT_EQ(trades[2]->price, 102);
  EXPECT_EQ(trades[2]->quantity, 30);

  EXPECT_EQ(marketBuy->remQuantity, 0);

  EXPECT_EQ(sell1->remQuantity, 0);
  EXPECT_EQ(sell2->remQuantity, 0);
  EXPECT_EQ(sell3->remQuantity, 20);

  cleanupTrades(trades);

  engine.printOrderBook("AAPL");
}

// ============================================================
// 9. MARKET SELL across multiple price levels
//
// BID:
//
// 102 → 30
// 101 → 40
// 100 → 50
//
// MARKET SELL = 100
// ============================================================

void test_market_sell_multiple_levels() {

  std::cout << "\n========== TEST 9: MARKET SELL MULTIPLE LEVELS ==========\n";

  MatchingEngine engine;

  auto *buy1 = new Order(1, Side::BUY, OrderType::LIMIT, 102, 30, 1);

  auto *buy2 = new Order(2, Side::BUY, OrderType::LIMIT, 101, 40, 2);

  auto *buy3 = new Order(3, Side::BUY, OrderType::LIMIT, 100, 50, 3);

  auto *marketSell = new Order(4, Side::SELL, OrderType::MARKET, 0, 100, 4);

  engine.execute("AAPL", buy1);
  engine.execute("AAPL", buy2);
  engine.execute("AAPL", buy3);

  auto trades = engine.execute("AAPL", marketSell);

  printTrades(trades);

  EXPECT_EQ(trades.size(), 3);

  EXPECT_EQ(trades[0]->price, 102);
  EXPECT_EQ(trades[0]->quantity, 30);

  EXPECT_EQ(trades[1]->price, 101);
  EXPECT_EQ(trades[1]->quantity, 40);

  EXPECT_EQ(trades[2]->price, 100);
  EXPECT_EQ(trades[2]->quantity, 30);

  EXPECT_EQ(marketSell->remQuantity, 0);

  EXPECT_EQ(buy1->remQuantity, 0);
  EXPECT_EQ(buy2->remQuantity, 0);
  EXPECT_EQ(buy3->remQuantity, 20);

  cleanupTrades(trades);

  engine.printOrderBook("AAPL");
}

// ============================================================
// 10. MARKET BUY with insufficient liquidity
//
// ASK = 50
// MARKET BUY = 100
//
// Expected:
//
// 50 executed
// 50 remaining
// nullptr
//
// Remaining MARKET quantity should NOT enter book.
// ============================================================

void test_market_buy_insufficient_liquidity() {

  std::cout
      << "\n========== TEST 10: MARKET BUY INSUFFICIENT LIQUIDITY ==========\n";

  MatchingEngine engine;

  auto *sell = new Order(1, Side::SELL, OrderType::LIMIT, 100, 50, 1);

  auto *marketBuy = new Order(2, Side::BUY, OrderType::MARKET, 0, 100, 2);

  engine.execute("AAPL", sell);

  auto trades = engine.execute("AAPL", marketBuy);

  printTrades(trades);

  EXPECT_EQ(trades.size(), 2);

  EXPECT_EQ(trades[0]->quantity, 50);
  EXPECT_EQ(trades[0]->price, 100);

  EXPECT_TRUE(trades[1] == nullptr);

  EXPECT_EQ(marketBuy->remQuantity, 50);

  EXPECT_EQ(sell->remQuantity, 0);

  cleanupTrades(trades);

  engine.printOrderBook("AAPL");
}

// ============================================================
// 11. MARKET order against empty book
// ============================================================

void test_market_order_empty_book() {

  std::cout << "\n========== TEST 11: MARKET ORDER EMPTY BOOK ==========\n";

  MatchingEngine engine;

  auto *marketBuy = new Order(1, Side::BUY, OrderType::MARKET, 0, 100, 1);

  auto trades = engine.execute("AAPL", marketBuy);

  printTrades(trades);

  EXPECT_EQ(trades.size(), 1);
  EXPECT_TRUE(trades[0] == nullptr);

  EXPECT_EQ(marketBuy->remQuantity, 100);

  cleanupTrades(trades);

  engine.printOrderBook("AAPL");
}

// ============================================================
// 12. MARKET SELL against empty book
// ============================================================

void test_market_sell_empty_book() {

  std::cout << "\n========== TEST 12: MARKET SELL EMPTY BOOK ==========\n";

  MatchingEngine engine;

  auto *marketSell = new Order(1, Side::SELL, OrderType::MARKET, 0, 100, 1);

  auto trades = engine.execute("AAPL", marketSell);

  printTrades(trades);

  EXPECT_EQ(trades.size(), 1);
  EXPECT_TRUE(trades[0] == nullptr);

  EXPECT_EQ(marketSell->remQuantity, 100);

  cleanupTrades(trades);
}

// ============================================================
// 13. LIMIT BUY crosses multiple levels
//
// ASK:
//
// 100 → 50
// 101 → 50
// 102 → 50
//
// LIMIT BUY 120 @ 102
//
// Expected:
//
// 50 @ 100
// 50 @ 101
// 20 @ 102
// ============================================================

void test_limit_buy_multiple_levels() {

  std::cout << "\n========== TEST 13: LIMIT BUY MULTIPLE LEVELS ==========\n";

  MatchingEngine engine;

  auto *sell1 = new Order(1, Side::SELL, OrderType::LIMIT, 100, 50, 1);

  auto *sell2 = new Order(2, Side::SELL, OrderType::LIMIT, 101, 50, 2);

  auto *sell3 = new Order(3, Side::SELL, OrderType::LIMIT, 102, 50, 3);

  auto *buy = new Order(4, Side::BUY, OrderType::LIMIT, 102, 120, 4);

  engine.execute("AAPL", sell1);
  engine.execute("AAPL", sell2);
  engine.execute("AAPL", sell3);

  auto trades = engine.execute("AAPL", buy);

  printTrades(trades);

  EXPECT_EQ(trades.size(), 3);

  EXPECT_EQ(trades[0]->price, 100);
  EXPECT_EQ(trades[0]->quantity, 50);

  EXPECT_EQ(trades[1]->price, 101);
  EXPECT_EQ(trades[1]->quantity, 50);

  EXPECT_EQ(trades[2]->price, 102);
  EXPECT_EQ(trades[2]->quantity, 20);

  EXPECT_EQ(buy->remQuantity, 0);
  EXPECT_EQ(sell3->remQuantity, 30);

  cleanupTrades(trades);
}

// ============================================================
// 14. LIMIT SELL crosses multiple levels
// ============================================================

void test_limit_sell_multiple_levels() {

  std::cout << "\n========== TEST 14: LIMIT SELL MULTIPLE LEVELS ==========\n";

  MatchingEngine engine;

  auto *buy1 = new Order(1, Side::BUY, OrderType::LIMIT, 102, 50, 1);

  auto *buy2 = new Order(2, Side::BUY, OrderType::LIMIT, 101, 50, 2);

  auto *buy3 = new Order(3, Side::BUY, OrderType::LIMIT, 100, 50, 3);

  auto *sell = new Order(4, Side::SELL, OrderType::LIMIT, 100, 120, 4);

  engine.execute("AAPL", buy1);
  engine.execute("AAPL", buy2);
  engine.execute("AAPL", buy3);

  auto trades = engine.execute("AAPL", sell);

  printTrades(trades);

  EXPECT_EQ(trades.size(), 3);

  EXPECT_EQ(trades[0]->price, 102);
  EXPECT_EQ(trades[0]->quantity, 50);

  EXPECT_EQ(trades[1]->price, 101);
  EXPECT_EQ(trades[1]->quantity, 50);

  EXPECT_EQ(trades[2]->price, 100);
  EXPECT_EQ(trades[2]->quantity, 20);

  EXPECT_EQ(sell->remQuantity, 0);
  EXPECT_EQ(buy3->remQuantity, 30);

  cleanupTrades(trades);
}

// ============================================================
// 15. Multiple symbols
// ============================================================

void test_multiple_symbols() {

  std::cout << "\n========== TEST 15: MULTIPLE SYMBOLS ==========\n";

  MatchingEngine engine;

  auto *appleSell = new Order(1, Side::SELL, OrderType::LIMIT, 100, 100, 1);

  auto *msftSell = new Order(2, Side::SELL, OrderType::LIMIT, 200, 100, 2);

  auto *appleBuy = new Order(3, Side::BUY, OrderType::LIMIT, 100, 100, 3);

  engine.execute("AAPL", appleSell);
  engine.execute("MSFT", msftSell);

  auto trades = engine.execute("AAPL", appleBuy);

  printTrades(trades);

  EXPECT_EQ(trades.size(), 1);

  EXPECT_EQ(trades[0]->price, 100);
  EXPECT_EQ(trades[0]->quantity, 100);

  EXPECT_EQ(appleBuy->remQuantity, 0);
  EXPECT_EQ(appleSell->remQuantity, 0);

  EXPECT_EQ(msftSell->remQuantity, 100);

  cleanupTrades(trades);

  engine.printOrderBook("AAPL");
  engine.printOrderBook("MSFT");
}

// ============================================================
// 16. Complex FIFO + multiple levels + partial fill
// ============================================================

void test_complex_matching() {

  std::cout << "\n========== TEST 16: COMPLEX MATCHING ==========\n";

  MatchingEngine engine;

  // Price 100
  auto *sell1 = new Order(1, Side::SELL, OrderType::LIMIT, 100, 30, 1);

  auto *sell2 = new Order(2, Side::SELL, OrderType::LIMIT, 100, 40, 2);

  // Price 101
  auto *sell3 = new Order(3, Side::SELL, OrderType::LIMIT, 101, 50, 3);

  // Market BUY
  auto *marketBuy = new Order(4, Side::BUY, OrderType::MARKET, 0, 90, 4);

  engine.execute("AAPL", sell1);
  engine.execute("AAPL", sell2);
  engine.execute("AAPL", sell3);

  auto trades = engine.execute("AAPL", marketBuy);

  printTrades(trades);

  EXPECT_EQ(trades.size(), 3);

  // FIFO at 100
  EXPECT_EQ(trades[0]->sellOrderId, 1);
  EXPECT_EQ(trades[0]->price, 100);
  EXPECT_EQ(trades[0]->quantity, 30);

  EXPECT_EQ(trades[1]->sellOrderId, 2);
  EXPECT_EQ(trades[1]->price, 100);
  EXPECT_EQ(trades[1]->quantity, 40);

  // Then move to 101
  EXPECT_EQ(trades[2]->sellOrderId, 3);
  EXPECT_EQ(trades[2]->price, 101);
  EXPECT_EQ(trades[2]->quantity, 20);

  EXPECT_EQ(marketBuy->remQuantity, 0);

  EXPECT_EQ(sell1->remQuantity, 0);
  EXPECT_EQ(sell2->remQuantity, 0);
  EXPECT_EQ(sell3->remQuantity, 30);

  cleanupTrades(trades);
}

// ============================================================
// MAIN
// ============================================================

int main() {

  test_limit_order_empty_book();

  test_limit_buy_matches_sell();

  test_exact_price_match();

  test_limit_buy_does_not_cross();

  test_partial_buy_fill();

  test_partial_sell_fill();

  test_fifo();

  test_market_buy_multiple_levels();

  test_market_sell_multiple_levels();

  test_market_buy_insufficient_liquidity();

  test_market_order_empty_book();

  test_market_sell_empty_book();

  test_limit_buy_multiple_levels();

  test_limit_sell_multiple_levels();

  test_multiple_symbols();

  test_complex_matching();

  std::cout << "\n";
  std::cout << "========================================\n";
  std::cout << "        MATCHING ENGINE RESULTS         \n";
  std::cout << "========================================\n";
  std::cout << "Passed : " << testsPassed << "\n";
  std::cout << "Failed : " << testsFailed << "\n";
  std::cout << "========================================\n";

  return testsFailed == 0 ? 0 : 1;
}