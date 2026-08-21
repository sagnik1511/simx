
#include "../include/matchingEngine.hpp"

void MatchingEngine::updateBooks(const std::string &symbol, Order *order) {

  // Ignore market orders as they are not added to the order book
  if (order->orderType == OrderType::MARKET) {
    return;
  }

  // Create orderbook if symbol isn't present
  if (orderBooks.find(symbol) == orderBooks.end()) {
    orderBooks[symbol] = new OrderBook();
  }

  // Add order to the appropriate side of the order book
  if (order->side == Side::BUY) {

    // Create price level if it doesn't exist
    if (orderBooks[symbol]->buySide.find(order->price) ==
        orderBooks[symbol]->buySide.end()) {
      orderBooks[symbol]->buySide[order->price] = new PriceLevel();
    }

    // Add order to the price level
    orderBooks[symbol]->buySide[order->price]->orders.push_back(order);
    orderIdx[order->orderId] = order;
  } else {

    // Create price level if it doesn't exist
    if (orderBooks[symbol]->sellSide.find(order->price) ==
        orderBooks[symbol]->sellSide.end()) {
      orderBooks[symbol]->sellSide[order->price] = new PriceLevel();
    }

    // Add order to the price level
    orderBooks[symbol]->sellSide[order->price]->orders.push_back(order);
    orderIdx[order->orderId] = order;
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

void MatchingEngine::printOrderBook(const std::string &symbol) {
  if (orderBooks.find(symbol) == orderBooks.end()) {
    std::cout << "No order book for symbol: " << symbol << std::endl;
    return;
  }

  OrderBook *orderBook = orderBooks[symbol];

  std::cout << "Order Book for symbol: " << symbol << std::endl;

  // Print Bids
  std::cout << Color::Green << "[#]Bids" << std::endl;
  std::cout << Color::Green << "====================" << std::endl;
  for (const auto &priceLevel : orderBook->buySide) {
    uint64_t price = priceLevel.first;
    uint64_t totalQuantity = 0;

    for (const auto &order : priceLevel.second->orders) {
      totalQuantity += order->remQuantity;
    }

    std::cout << Color::Green << "Price=" << price
              << ", Quantity=" << totalQuantity << std::endl;
  }

  // Print Asks
  std::cout << Color::Red << "[#]Asks" << std::endl;
  std::cout << Color::Red << "====================" << std::endl;
  for (const auto &priceLevel : orderBook->sellSide) {
    uint64_t price = priceLevel.first;
    uint64_t totalQuantity = 0;

    for (const auto &order : priceLevel.second->orders) {
      totalQuantity += order->remQuantity;
    }

    std::cout << Color::Red << "Price=" << price
              << ", Quantity=" << totalQuantity << std::endl;
  }
  std::cout << "\n";
}

std::pair<OrderResponse, std::vector<Trade *>>
MatchingEngine::execute(const std::string &symbol, Order *order) {

  std::vector<Trade *> executedTrades;

  // Iterate through the opposite side of the order book and match orders
  // until no more matches can be made or the order is fully filled
  while (order->remQuantity > 0) {

    // If the order book for the symbol doesn't exist, we can't match
    if (orderBooks.find(symbol) == orderBooks.end()) {
      updateBooks(symbol, order);

      break;
    }

    OrderBook *book = orderBooks[symbol];

    // If the order is a buy order, we need to check the sell side of the order
    // book
    if (order->side == Side::BUY) {
      if (book->sellSide.empty()) {
        updateBooks(symbol, order);

        break;
      }

      // Price Match : Order Buy Price >= Best Ask Price
      auto bestAsk = book->sellSide.begin();
      uint64_t bestAskPrice = bestAsk->first;
      PriceLevel *pricelevel = bestAsk->second;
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
          book->sellSide.erase(bestAsk);
        }
      } else {
        // If the order cannot be matched, we need to add it to the order book
        updateBooks(symbol, order);

        break;
      }
    } else if (order->side == Side::SELL) {

      // If the order is a sell order, we need to check the buy side of the
      // order book
      if (book->buySide.empty()) {
        updateBooks(symbol, order);

        break;
      }

      // Price Match : Order Sell Price <= Best Bid Price
      auto bestBid = book->buySide.begin();
      uint64_t bestBidPrice = bestBid->first;
      PriceLevel *pricelevel = bestBid->second;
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
          book->buySide.erase(bestBid);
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

    response.status = OrderStatus::CANCELLED;
  } else if (response.filledQuantity == order->quantity) {
    response.status = OrderStatus::FILLED;
  } else if (response.filledQuantity > 0) {
    response.status = OrderStatus::PARTIALLY_FILLED;
  }

  return std::make_pair(response, executedTrades);
};

std::pair<OrderResponse, Order *>
MatchingEngine::cancel(const std::string &symbol, uint64_t orderId) {

  if (orderIdx.find(orderId) == orderIdx.end()) {
    return std::make_pair(
        OrderResponse(orderId, OrderStatus::REJECTED, 0, 0, nowNano()),
        nullptr);
  }

  Order *order = orderIdx[orderId];
  PriceLevel *priceLevel;
  // Find prie level and remove order from it
  if (order->side == Side::BUY) {
    priceLevel = orderBooks.at(symbol)->buySide.at(order->price);
  } else {
    priceLevel = orderBooks.at(symbol)->sellSide.at(order->price);
  }

  for (auto it = priceLevel->orders.begin(); it != priceLevel->orders.end();
       ++it) {
    if ((*it)->orderId == orderId) {
      priceLevel->orders.erase(it);
      orderIdx.erase(orderId);
      break;
    }
  }

  if (priceLevel->orders.empty()) {
    delete priceLevel;
    if (order->side == Side::BUY) {
      orderBooks[symbol]->buySide.erase(order->price);
    } else {
      orderBooks[symbol]->sellSide.erase(order->price);
    }
  }

  return std::make_pair(OrderResponse(orderId, OrderStatus::CANCELLED,
                                      order->quantity - order->remQuantity,
                                      order->remQuantity, nowNano()),
                        order);
}

std::pair<OrderResponse, std::vector<Trade *>>
MatchingEngine::modify(const std::string &symbol, uint64_t orderId,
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