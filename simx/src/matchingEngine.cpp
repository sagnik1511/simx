
#include "../include/matchingEngine.hpp"

void MatchingEngine::updateBooks(const Instrument &symbol, Order *order) {

  // Ignore market orders as they are not added to the order book
  if (order->orderType == OrderType::MARKET) {
    return;
  }

  // Create orderbook if symbol isn't present
  if (orderBooks[symbol] == nullptr) {
    orderBooks[symbol] = new OrderBook(); // TODO:unique_ptr
  }

  // Calculate the index for the price level in the order book arrays
  // Example: If startPrice = 10000, order->price = 10050, then priceIndex =
  // 10050 - 10000 + 50000 = 50050
  uint64_t priceIndex = order->price - startPrice + MAX_PRICE_RANGE;

  if (order->side == Side::BUY) {

    // Create price level if it doesn't exist
    if (orderBooks[symbol]->buySide[priceIndex] == nullptr) {
      orderBooks[symbol]->buySide[priceIndex] = new PriceLevel();
    }

    // Add order to the price level
    PriceLevel *priceLevel = orderBooks[symbol]->buySide[priceIndex];
    auto position = priceLevel->orders.insert(priceLevel->orders.end(), order);
    orderBooks[symbol]->buyPrices.insert(order->price);
    orderIdx[order->orderId] = {position};
  } else {

    // Create price level if it doesn't exist
    if (orderBooks[symbol]->sellSide[priceIndex] == nullptr) {
      orderBooks[symbol]->sellSide[priceIndex] = new PriceLevel();
    }

    // Add order to the price level
    PriceLevel *priceLevel = orderBooks[symbol]->sellSide[priceIndex];
    auto position = priceLevel->orders.insert(priceLevel->orders.end(), order);
    orderBooks[symbol]->sellPrices.insert(order->price);
    orderIdx[order->orderId] = {position};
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

  auto it = orderBooks[symbol];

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
        orderBook->buySide[*price - startPrice + MAX_PRICE_RANGE];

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
        orderBook->sellSide[*price - startPrice + MAX_PRICE_RANGE];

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
        executedTrades);
  }

  if (symbol >= INSTRUMENT_REGISTRY_SIZE) {
    return std::make_pair(
        OrderResponse(order->orderId, OrderStatus::REJECTED, 0, 0, nowNano()),
        executedTrades);
  }

  if (order->orderType == OrderType::LIMIT &&
      (order->price < startPrice - MAX_PRICE_RANGE ||
       order->price > startPrice + MAX_PRICE_RANGE)) {
    return std::make_pair(
        OrderResponse(order->orderId, OrderStatus::REJECTED, 0, 0, nowNano()),
        executedTrades);
  }

  // Iterate through the opposite side of the order book and match orders
  // until no more matches can be made or the order is fully filled
  while (order->remQuantity > 0) {

    // If the order book for the symbol doesn't exist, we can't match
    if (orderBooks[symbol] == nullptr) {
      updateBooks(symbol, order);
      break;
    }

    OrderBook *book = orderBooks[symbol];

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
      PriceLevel *pricelevel = book->sellSide[priceIndex];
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
          delete pricelevel;
          book->sellSide[priceIndex] = nullptr;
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
      PriceLevel *pricelevel = book->buySide[priceIndex];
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
          delete pricelevel;
          book->buySide[priceIndex] = nullptr;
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

  return std::make_pair(response, executedTrades);
};

std::pair<OrderResponse, Order *>
MatchingEngine::cancel(const Instrument &symbol, uint64_t orderId) {

  auto idx = orderIdx.find(orderId);

  if (idx == orderIdx.end()) {

    return std::make_pair(
        OrderResponse(orderId, OrderStatus::REJECTED, 0, 0, nowNano()),
        nullptr);
  }

  // Get the iterator directly.
  auto position = idx->second.position;

  // Get the actual order.
  Order *order = *position;

  // Calculate price index.
  uint64_t priceIndex = order->price - startPrice + MAX_PRICE_RANGE;

  OrderBook *book = orderBooks[symbol];

  // Find the price level directly from the price array.
  PriceLevel *priceLevel;

  if (order->side == Side::BUY) {
    priceLevel = book->buySide[priceIndex];
  } else {
    priceLevel = book->sellSide[priceIndex];
  }

  // Direct O(1) removal.
  priceLevel->orders.erase(position);

  // Remove order from lookup.
  orderIdx.erase(idx);

  // If price level is now empty, remove the level.
  if (priceLevel->orders.empty()) {

    delete priceLevel;

    if (order->side == Side::BUY) {

      book->buySide[priceIndex] = nullptr;
      book->buyPrices.erase(order->price);

    } else {

      book->sellSide[priceIndex] = nullptr;
      book->sellPrices.erase(order->price);
    }
  }

  return std::make_pair(OrderResponse(orderId, OrderStatus::CANCELLED,
                                      order->quantity - order->remQuantity,
                                      order->remQuantity, nowNano()),
                        order);
}

std::pair<OrderResponse, std::vector<Trade *>>
MatchingEngine::modify(const Instrument &symbol, uint64_t orderId,
                       uint64_t newPrice, uint64_t newQuantity) {

  // Cancel the existing order

  auto [cancelResponse, order] = cancel(symbol, orderId);
  if (cancelResponse.status == OrderStatus::REJECTED) {
    return std::make_pair(cancelResponse, std::vector<Trade *>());
  }

  // Modify cancelled order
  order->price = newPrice;
  order->quantity = order->remQuantity = newQuantity;

  return execute(symbol, order);
}