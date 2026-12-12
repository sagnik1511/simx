
#include "../include/matchingEngine.hpp"

#include <stdexcept>

OrderBook &MatchingEngine::ensureBook(Instrument symbol) {
  auto &book = orderBooks[symbol];
  if (!book) {
    book = std::make_unique<OrderBook>();
  }
  return *book;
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

  auto &book = ensureBook(symbol);
  const uint64_t priceIndex = order->price - startPrice + MAX_PRICE_RANGE;
  const bool isBuy = order->side == Side::BUY;
  auto &level = isBuy ? book.buySide[priceIndex] : book.sellSide[priceIndex];
  if (!level) {
    auto newLevel = std::make_unique<PriceLevel>();
    auto &prices = isBuy ? book.buyPrices : book.sellPrices;
    prices.insert(order->price);
    level = std::move(newLevel);
  }

  auto position = level->orders.insert(level->orders.end(), order);
  orderIdx[order->orderId] = {position, symbol};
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
        orderBook->buySide[*price - startPrice + MAX_PRICE_RANGE].get();

    if (priceLevel == nullptr)
      continue;

    uint64_t totalQuantity = 0;

    for (const auto &order : priceLevel->orders) {
      totalQuantity += order->remQuantity;
    }

    std::cout << Color::Green << "Price=" << *price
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
        orderBook->sellSide[*price - startPrice + MAX_PRICE_RANGE].get();

    if (priceLevel == nullptr)
      continue;

    uint64_t totalQuantity = 0;

    for (const auto &order : priceLevel->orders) {
      totalQuantity += order->remQuantity;
    }

    std::cout << Color::Red << "Price=" << *price
              << ", Quantity=" << totalQuantity << std::endl;
  }

  // Come to default color
  std::cout << Color::Reset << '\n';
}

std::pair<OrderResponse, std::vector<Trade *>>
MatchingEngine::execute(const Instrument &symbol, Order *order) {

  std::vector<Trade *> executedTrades;

  if (orderIdx.find(order->orderId) != orderIdx.end()) {
    // std::cerr << "Order ID already exists: " << order->orderId << std::endl;
    return std::make_pair(
        OrderResponse(order->orderId, OrderStatus::REJECTED, 0, 0, nowNano()),
        std::move(executedTrades));
  }

  if (symbol >= INSTRUMENT_REGISTRY_SIZE) {
    return std::make_pair(
        OrderResponse(order->orderId, OrderStatus::REJECTED, 0, 0, nowNano()),
        std::move(executedTrades));
  }

  if (order->orderType == OrderType::LIMIT && !validPrice(order->price)) {
    return std::make_pair(
        OrderResponse(order->orderId, OrderStatus::REJECTED, 0, 0, nowNano()),
        std::move(executedTrades));
  }

  // Iterate through the opposite side of the order book and match orders
  // until no more matches can be made or the order is fully filled
  while (order->remQuantity > 0) {

    // If the order book for the symbol doesn't exist, we can't match
    if (orderBooks[symbol] == nullptr) {
      updateBooks(symbol, order);
      break;
    }

    OrderBook *book = orderBooks[symbol].get();

    // If the order is a buy order, we need to check the sell side of the order
    // book
    if (order->side == Side::BUY) {
      if (book->sellPrices.empty()) {
        updateBooks(symbol, order);
        break;
      }

      // Price Match : Order Buy Price >= Best Ask Price
      uint64_t bestAskPrice = *book->sellPrices.begin();
      uint64_t priceIndex = bestAskPrice - startPrice + MAX_PRICE_RANGE;
      PriceLevel *pricelevel = book->sellSide[priceIndex].get();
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
          Trade *trade =
              new Trade(++tradeIdCounter, order->orderId, sellOrder->orderId,
                        bestAskPrice, tradeQuantity, nowNano());

          // Add the trade to the executed trades and update the remaining
          // quantities
          executedTrades.push_back(trade);
          order->remQuantity -= tradeQuantity;
          sellOrder->remQuantity -= tradeQuantity;

          // If the sell order is fully filled, remove it from the price level
          if (sellOrder->remQuantity == 0) {
            orderIdx.erase(sellOrder->orderId);
            orders.pop_front();
          }
        }
        if (orders.empty()) {
          book->sellSide[priceIndex].reset();
          book->sellPrices.erase(bestAskPrice);
        }
      } else {
        // If the order cannot be matched, we need to add it to the order book
        updateBooks(symbol, order);

        break;
      }
    } else if (order->side == Side::SELL) {

      // If the order is a sell order, we need to check the buy side of the
      // order book
      if (book->buyPrices.empty()) {
        updateBooks(symbol, order);

        break;
      }

      // Price Match : Order Sell Price <= Best Bid Price

      uint64_t bestBidPrice = *book->buyPrices.rbegin();
      uint64_t priceIndex = bestBidPrice - startPrice + MAX_PRICE_RANGE;
      PriceLevel *pricelevel = book->buySide[priceIndex].get();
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

          Trade *trade =
              new Trade(++tradeIdCounter, buyOrder->orderId, order->orderId,
                        bestBidPrice, tradeQuantity, nowNano());

          // Add the trade to the executed trades and update the remaining
          // quantities
          executedTrades.push_back(trade);
          order->remQuantity -= tradeQuantity;
          buyOrder->remQuantity -= tradeQuantity;

          // If the buy order is fully filled, remove it from the price level
          if (buyOrder->remQuantity == 0) {
            orderIdx.erase(buyOrder->orderId);
            orders.pop_front();
          }
        }
        if (orders.empty()) {
          book->buySide[priceIndex].reset();
          book->buyPrices.erase(bestBidPrice);
        }
      } else {
        // If the order cannot be matched, we need to add it to the order book
        updateBooks(symbol, order);

        break;
      }
    } else {
      std::cerr << "Invalid order side" << std::endl;
      break;
    }
  }

  if (!executedTrades.empty()) {
    lastTradedPrices[symbol] = executedTrades.back()->price;
  }

  if (order->remQuantity > 0) {
    executedTrades.push_back(nullptr);
  }

  // Create an OrderResponse object to return the status of the order
  OrderResponse response(order->orderId, OrderStatus::ACCEPTED,
                         order->quantity - order->remQuantity,
                         order->remQuantity, nowNano());

  // Market orders are cancelled if they are not filled immediately
  if (order->orderType == OrderType::MARKET && response.filledQuantity == 0) {
    response.status = OrderStatus::REJECTED;
  } else if (response.filledQuantity == order->quantity) {
    response.status = OrderStatus::FILLED;
  } else if (response.filledQuantity > 0 && response.remainingQuantity > 0) {
    response.status = OrderStatus::PARTIALLY_FILLED;
  }

  return std::make_pair(response, std::move(executedTrades));
};

Order *MatchingEngine::removeOrder(const Instrument &symbol, uint64_t orderId) {
  auto idx = orderIdx.find(orderId);
  if (idx == orderIdx.end() || idx->second.instrument != symbol) {
    return nullptr;
  }

  // Get the iterator directly.
  auto position = idx->second.position;

  // Get the actual order.
  Order *order = *position;

  // Calculate price index.
  uint64_t priceIndex = order->price - startPrice + MAX_PRICE_RANGE;

  OrderBook *book = orderBooks[symbol].get();

  // Find the price level directly from the price array.
  PriceLevel *priceLevel;

  if (order->side == Side::BUY) {
    priceLevel = book->buySide[priceIndex].get();
  } else {
    priceLevel = book->sellSide[priceIndex].get();
  }

  // Direct O(1) removal.
  priceLevel->orders.erase(position);

  // Remove order from lookup.
  orderIdx.erase(idx);

  // If price level is now empty, remove the level.
  if (priceLevel->orders.empty()) {

    if (order->side == Side::BUY) {

      book->buySide[priceIndex].reset();
      book->buyPrices.erase(order->price);

    } else {

      book->sellSide[priceIndex].reset();
      book->sellPrices.erase(order->price);
    }
  }

  return order;
}

std::pair<OrderResponse, Order *>
MatchingEngine::cancel(const Instrument &symbol, uint64_t orderId) {
  Order *order = removeOrder(symbol, orderId);
  if (order == nullptr) {
    return {OrderResponse(orderId, OrderStatus::REJECTED, 0, 0, nowNano()), nullptr};
  }
  return std::make_pair(OrderResponse(orderId, OrderStatus::CANCELLED,
                                      order->quantity - order->remQuantity,
                                      order->remQuantity, nowNano()),
                        order);
}

std::pair<OrderResponse, std::vector<Trade *>>
MatchingEngine::modify(const Instrument &symbol, uint64_t orderId,
                       uint64_t newPrice, uint64_t newQuantity) {
  if (!validPrice(newPrice)) {
    return {OrderResponse(orderId, OrderStatus::REJECTED, 0, 0, nowNano()), {}};
  }

  Order *order = removeOrder(symbol, orderId);
  if (order == nullptr) {
    return {OrderResponse(orderId, OrderStatus::REJECTED, 0, 0, nowNano()), {}};
  }

  // Modify cancelled order
  order->price = newPrice;
  order->quantity = order->remQuantity = newQuantity;

  return execute(symbol, order);
}