
#include "../include/matchingEngine.hpp"

#include <iterator>
#include <new>
#include <stdexcept>

#if defined(__APPLE__)
#include <time.h>
#endif

namespace {

uint64_t matchingTimestamp() {
#if defined(__APPLE__)
  // Read epoch nanoseconds directly and keep a separate clock read per fill.
  return clock_gettime_nsec_np(CLOCK_REALTIME);
#else
  return nowNano();
#endif
}

} // namespace

OrderBook &MatchingEngine::ensureBook(Instrument symbol) {
  auto &book = orderBooks[symbol];
  if (!book) {
    book = std::make_unique<OrderBook>(&bookNodes, tickSizes[symbol]);
  }
  return *book;
}

void MatchingEngine::setTickSize(Instrument symbol, uint64_t tickSize) {
  auto &configured = tickSizes.at(symbol);
  if (tickSize == 0 || tickSize > MAX_PRICE) {
    throw std::invalid_argument("Tick size outside the engine price range");
  }
  if (orderBooks[symbol]) {
    throw std::logic_error("Set the tick size before allocating the instrument book");
  }
  if (lastTradedPrices[symbol] % tickSize != 0) {
    throw std::invalid_argument("Opening LTP is off-grid for " + INSTRUMENT_REGISTRY[symbol]);
  }
  configured = tickSize;
}

size_t MatchingEngine::allocatedPriceLevels(Instrument symbol) const {
  const auto &book = orderBooks.at(symbol);
  return book ? book->buySide.size() : 0;
}

void MatchingEngine::warmUp(const std::vector<Instrument> &activeInstruments,
                            size_t expectedLiveOrders) {
  for (const Instrument symbol : activeInstruments) {
    if (symbol >= INSTRUMENT_REGISTRY_SIZE) {
      throw std::out_of_range("Unknown instrument in matching engine warmup");
    }
  }

  const double capacity =
      static_cast<double>(orderIdx.bucket_count()) * orderIdx.max_load_factor();
  if (expectedLiveOrders > capacity) {
    orderIdx.reserve(expectedLiveOrders);
  }
  for (const Instrument symbol : activeInstruments) {
    ensureBook(symbol);
  }
}

void MatchingEngine::updateBooks(const Instrument &symbol, Order *order) {

  // Ignore market orders as they are not added to the order book
  if (order->orderType == OrderType::MARKET) {
    return;
  }

  const auto tickSize = tickSizes.at(symbol);
  const auto index = priceIndex(order->price, tickSize);
  if (!validPrice(order->price) || index * tickSize != order->price) {
    throw std::invalid_argument("Cannot rest a limit order outside the price grid");
  }
  restOrder(symbol, order, index);
}

void MatchingEngine::restOrder(Instrument symbol, Order *order, uint64_t index) {
  if (order->orderType == OrderType::MARKET) {
    return;
  }
  auto &book = ensureBook(symbol);
  const bool isBuy = order->side == Side::BUY;
  auto &level = isBuy ? book.buySide[index] : book.sellSide[index];
  auto &prices = isBuy ? book.buyPrices : book.sellPrices;
  if (!level) {
    auto allocator = std::pmr::polymorphic_allocator<PriceLevel>(&bookNodes);
    auto *storage = allocator.allocate(1);
    PriceLevelPtr newLevel(::new (static_cast<void *>(storage)) PriceLevel(&bookNodes));
    prices.insert(index);
    level = std::move(newLevel);
  }

  auto position = level->orders.end();
  try {
    position = level->orders.insert(position, order);
    orderIdx[order->orderId] = {position, symbol};
  } catch (...) {
    if (position != level->orders.end()) {
      level->orders.erase(position);
    }
    if (level->orders.empty()) {
      prices.erase(index);
      level.reset();
    }
    throw;
  }
}

// OrderBook Viz structure

// Bids
// ====================
// Price=100.5, Quantity=500
// Price=100.0, Quantity=300

// Asks
//  ====================
//  Price=101.0, Quantity=200
//  Price=101.5, Quantity=400

void MatchingEngine::printOrderBook(const Instrument &symbol) {

  auto *it = orderBooks[symbol].get();

  if (it == nullptr) {
    std::cout << "No order book for symbol: " << symbol << std::endl;
    return;
  }

  OrderBook *orderBook = it;

  std::string symbolName = INSTRUMENT_REGISTRY[symbol];

  std::cout << "Order Book for symbol: " << symbolName << std::endl;

  // --------------------------------------------------
  // BIDS
  // Highest price -> lowest price
  // --------------------------------------------------

  std::cout << Color::Green << "[#]Bids" << std::endl;
  std::cout << Color::Green << "====================" << std::endl;

  for (auto price = orderBook->buyPrices.rbegin();
       price != orderBook->buyPrices.rend(); ++price) {
    PriceLevel *priceLevel =
        orderBook->buySide[*price].get();

    if (priceLevel == nullptr)
      continue;

    uint64_t totalQuantity = 0;

    for (const auto &order : priceLevel->orders) {
      totalQuantity += order->remQuantity;
    }

    std::cout << Color::Green << "Price=" << *price * orderBook->tickSize
              << ", Quantity=" << totalQuantity << std::endl;
  }

  // --------------------------------------------------
  // ASKS
  // Lowest price -> highest price
  // --------------------------------------------------

  std::cout << Color::Red << "[#]Asks" << std::endl;
  std::cout << Color::Red << "====================" << std::endl;

  for (auto price = orderBook->sellPrices.begin();
       price != orderBook->sellPrices.end(); ++price) {
    PriceLevel *priceLevel =
        orderBook->sellSide[*price].get();

    if (priceLevel == nullptr)
      continue;

    uint64_t totalQuantity = 0;

    for (const auto &order : priceLevel->orders) {
      totalQuantity += order->remQuantity;
    }

    std::cout << Color::Red << "Price=" << *price * orderBook->tickSize
              << ", Quantity=" << totalQuantity << std::endl;
  }

  // Come to default color
  std::cout << Color::Reset << '\n';
}

OrderResponse MatchingEngine::execute(const Instrument &symbol, Order *order,
                                      std::vector<Trade> &executedTrades) try {
  executedTrades.clear();

  if (orderIdx.find(order->orderId) != orderIdx.end()) {
    // std::cerr << "Order ID already exists: " << order->orderId << std::endl;
    return {order->orderId, OrderStatus::REJECTED, 0, 0, matchingTimestamp()};
  }

  if (symbol >= INSTRUMENT_REGISTRY_SIZE) {
    return {order->orderId, OrderStatus::REJECTED, 0, 0, matchingTimestamp()};
  }

  uint64_t index = 0;
  if (order->orderType == OrderType::LIMIT) {
    const auto tickSize = tickSizes[symbol];
    index = priceIndex(order->price, tickSize);
    if (!validPrice(order->price) || index * tickSize != order->price) {
      return {order->orderId, OrderStatus::REJECTED, 0, 0, matchingTimestamp()};
    }
  }

  // Iterate through the opposite side of the order book and match orders
  // until no more matches can be made or the order is fully filled
  while (order->remQuantity > 0) {

    // If the order book for the symbol doesn't exist, we can't match
    if (orderBooks[symbol] == nullptr) {
      restOrder(symbol, order, index);
      break;
    }

    OrderBook *book = orderBooks[symbol].get();

    // If the order is a buy order, we need to check the sell side of the order
    // book
    if (order->side == Side::BUY) {
      if (book->sellPrices.empty()) {
        restOrder(symbol, order, index);
        break;
      }

      // Price Match : Order Buy Price >= Best Ask Price
      const auto bestAsk = book->sellPrices.begin();
      const auto slot = *bestAsk;
      const auto bestAskPrice = slot * book->tickSize;
      PriceLevel *pricelevel = book->sellSide[slot].get();
      if (order->orderType == OrderType::MARKET ||
          order->price >= bestAskPrice) {
        auto &orders = pricelevel->orders;

        // Iterate through the orders at the best ask price and
        // match them with the buy order
        while (!orders.empty() && order->remQuantity > 0) {
          Order *sellOrder = orders.front();
          // Fill trade quantity is the minimum of the remaining
          // quantities of the two orders
          uint64_t tradeQuantity =
              std::min(order->remQuantity, sellOrder->remQuantity);
          executedTrades.emplace_back(tradeIdCounter + 1, order->orderId, sellOrder->orderId,
                                      bestAskPrice, tradeQuantity,
                                      matchingTimestamp());
          ++tradeIdCounter;
          order->remQuantity -= tradeQuantity;
          sellOrder->remQuantity -= tradeQuantity;

          // If the sell order is fully filled, remove it from the price level
          if (sellOrder->remQuantity == 0) {
            orderIdx.erase(sellOrder->orderId);
            orders.pop_front();
          }
        }
        if (orders.empty()) {
          book->sellSide[slot].reset();
          book->sellPrices.erase(bestAsk);
        }
      } else {
        // If the order cannot be matched, we need to add it to the order book
        restOrder(symbol, order, index);
        break;
      }
    } else if (order->side == Side::SELL) {

      // If the order is a sell order, we need to check the buy side of the
      // order book
      if (book->buyPrices.empty()) {
        restOrder(symbol, order, index);
        break;
      }

      // Price Match : Order Sell Price <= Best Bid Price

      const auto bestBid = std::prev(book->buyPrices.end());
      const auto slot = *bestBid;
      const auto bestBidPrice = slot * book->tickSize;
      PriceLevel *pricelevel = book->buySide[slot].get();
      if (order->orderType == OrderType::MARKET ||
          order->price <= bestBidPrice) {

        // Iterate through the orders at the best bid price and
        // match them with the sell order
        auto &orders = pricelevel->orders;
        while (!orders.empty() && order->remQuantity > 0) {
          Order *buyOrder = orders.front();

          // Fill trade quantity is the minimum of the remaining
          // quantities of the two orders
          uint64_t tradeQuantity =
              std::min(order->remQuantity, buyOrder->remQuantity);

          executedTrades.emplace_back(tradeIdCounter + 1, buyOrder->orderId, order->orderId,
                                      bestBidPrice, tradeQuantity,
                                      matchingTimestamp());
          ++tradeIdCounter;
          order->remQuantity -= tradeQuantity;
          buyOrder->remQuantity -= tradeQuantity;

          // If the buy order is fully filled, remove it from the price level
          if (buyOrder->remQuantity == 0) {
            orderIdx.erase(buyOrder->orderId);
            orders.pop_front();
          }
        }
        if (orders.empty()) {
          book->buySide[slot].reset();
          book->buyPrices.erase(bestBid);
        }
      } else {
        // If the order cannot be matched, we need to add it to the order book
        restOrder(symbol, order, index);
        break;
      }
    } else {
      std::cerr << "Invalid order side" << std::endl;
      break;
    }
  }

  if (!executedTrades.empty()) {
    lastTradedPrices[symbol] = executedTrades.back().price;
  }

  // Create an OrderResponse object to return the status of the order
  OrderResponse response(order->orderId, OrderStatus::ACCEPTED,
                         order->quantity - order->remQuantity,
                         order->remQuantity, matchingTimestamp());

  // Market orders are cancelled if they are not filled immediately
  if (order->orderType == OrderType::MARKET && response.filledQuantity == 0) {
    response.status = OrderStatus::REJECTED;
  } else if (response.filledQuantity == order->quantity) {
    response.status = OrderStatus::FILLED;
  } else if (response.filledQuantity > 0 && response.remainingQuantity > 0) {
    response.status = OrderStatus::PARTIALLY_FILLED;
  }

  return response;
} catch (...) {
  // Earlier fills remain committed if the result buffer runs out of memory.
  if (!executedTrades.empty()) {
    lastTradedPrices[symbol] = executedTrades.back().price;
  }
  throw;
}

Order *MatchingEngine::removeOrder(const Instrument &symbol, uint64_t orderId) {
  auto idx = orderIdx.find(orderId);
  if (idx == orderIdx.end() || idx->second.instrument != symbol) {
    return nullptr;
  }

  // Get the iterator directly.
  auto position = idx->second.position;

  // Get the actual order.
  Order *order = *position;

  OrderBook *book = orderBooks[symbol].get();
  const auto index = priceIndex(order->price, book->tickSize);

  // Find the price level directly from the price array.
  PriceLevel *priceLevel;

  if (order->side == Side::BUY) {
    priceLevel = book->buySide[index].get();
  } else {
    priceLevel = book->sellSide[index].get();
  }

  // Direct O(1) removal.
  priceLevel->orders.erase(position);

  // Remove order from lookup.
  orderIdx.erase(idx);

  // If price level is now empty, remove the level.
  if (priceLevel->orders.empty()) {

    if (order->side == Side::BUY) {

      book->buySide[index].reset();
      book->buyPrices.erase(index);

    } else {

      book->sellSide[index].reset();
      book->sellPrices.erase(index);
    }
  }

  return order;
}

std::pair<OrderResponse, Order *>
MatchingEngine::cancel(const Instrument &symbol, uint64_t orderId) {
  Order *order = removeOrder(symbol, orderId);
  if (order == nullptr) {
    return {OrderResponse(orderId, OrderStatus::REJECTED, 0, 0,
                          matchingTimestamp()),
            nullptr};
  }
  return std::make_pair(OrderResponse(orderId, OrderStatus::CANCELLED,
                                      order->quantity - order->remQuantity,
                                      order->remQuantity, matchingTimestamp()),
                        order);
}

OrderResponse MatchingEngine::modify(const Instrument &symbol, uint64_t orderId,
                                     uint64_t newPrice, uint64_t newQuantity,
                                     std::vector<Trade> &executedTrades) {
  if (symbol >= INSTRUMENT_REGISTRY_SIZE || !validPrice(newPrice) ||
      (tickSizes[symbol] != 1 && newPrice % tickSizes[symbol] != 0)) {
    executedTrades.clear();
    return {orderId, OrderStatus::REJECTED, 0, 0, matchingTimestamp()};
  }

  Order *order = removeOrder(symbol, orderId);
  if (order == nullptr) {
    executedTrades.clear();
    return {orderId, OrderStatus::REJECTED, 0, 0, matchingTimestamp()};
  }

  // Modify cancelled order
  order->price = newPrice;
  order->quantity = order->remQuantity = newQuantity;

  return execute(symbol, order, executedTrades);
}

BestPrices MatchingEngine::bestPrices(Instrument symbol) const {
  BestPrices prices{};
  const auto &book = orderBooks.at(symbol);
  if (book && !book->buyPrices.empty()) {
    prices.bid = *book->buyPrices.rbegin() * book->tickSize;
  }
  if (book && !book->sellPrices.empty()) {
    prices.ask = *book->sellPrices.begin() * book->tickSize;
  }
  return prices;
}
