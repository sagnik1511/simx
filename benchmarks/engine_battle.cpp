#include "simx/simx.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_set>

namespace {

using Clock = std::chrono::steady_clock;
using Ns = std::chrono::nanoseconds;
using Quantity = std::uint64_t;

constexpr Instrument deepSymbols = 16;
constexpr unsigned ordersPerBook = 4096;
constexpr auto reserveLive = deepSymbols * ordersPerBook;
constexpr Quantity maxPrice = 100000;

enum class Action { Limit, Market, Cancel, Replace };

struct Command {
  Action action;
  Instrument symbol;
  std::uint64_t id;
  Side side = Side::BUY;
  Quantity price = 0;
  Quantity quantity = 0;
};

struct Resting {
  std::uint64_t id;
  Side side;
  Quantity price;
  Quantity original;
  Quantity leaves;
  std::size_t arrival;
};

bool better(const Resting &candidate, const Resting &current) {
  if (candidate.price == current.price) {
    return candidate.arrival < current.arrival;
  }
  return candidate.side == Side::BUY ? candidate.price > current.price
                                     : candidate.price < current.price;
}

class Reference {
  std::unordered_set<std::uint64_t> live;
  std::size_t arrival = 0;
  std::uint64_t tradeId = 0;

  static void erase(std::vector<Resting> &book,
                    std::vector<Resting>::iterator order) {
    *order = book.back();
    book.pop_back();
  }

public:
  std::array<std::vector<Resting>, INSTRUMENT_REGISTRY_SIZE> books;
  std::array<Quantity, INSTRUMENT_REGISTRY_SIZE> ltp{};
  std::vector<Trade> trades;

  std::size_t size() const { return live.size(); }

  BestPrices best(Instrument symbol) const {
    BestPrices quote;
    for (const auto &order : books[symbol]) {
      if (order.side == Side::BUY && (!quote.bid || order.price > *quote.bid)) {
        quote.bid = order.price;
      }
      if (order.side == Side::SELL &&
          (!quote.ask || order.price < *quote.ask)) {
        quote.ask = order.price;
      }
    }
    return quote;
  }

  OrderResponse apply(const Command &command) {
    trades.clear();
    const auto [action, symbol, id, direction, price, quantity] = command;
    auto &book = books[symbol];
    const OrderResponse rejected{id, OrderStatus::REJECTED, 0, 0, 0};
    const bool market = action == Action::Market;
    if (!market && action != Action::Cancel && price > maxPrice) {
      return rejected;
    }
    auto side = direction;
    if (action == Action::Cancel || action == Action::Replace) {
      const auto old = std::find_if(
          book.begin(), book.end(),
          [orderId = id](const Resting &order) { return order.id == orderId; });
      if (old == book.end()) {
        return rejected;
      }
      const auto previous = *old;
      live.erase(id);
      erase(book, old);
      if (action == Action::Cancel) {
        return {id, OrderStatus::CANCELLED, previous.original - previous.leaves,
                previous.leaves, 0};
      }
      side = previous.side;
    } else if (live.count(id)) {
      return rejected;
    }

    auto leaves = quantity;
    while (leaves > 0) {
      auto maker = book.end();
      for (auto candidate = book.begin(); candidate != book.end();
           ++candidate) {
        const bool crosses = side == Side::BUY ? price >= candidate->price
                                               : price <= candidate->price;
        if (candidate->side != side && (market || crosses) &&
            (maker == book.end() || better(*candidate, *maker))) {
          maker = candidate;
        }
      }
      if (maker == book.end()) {
        break;
      }
      const auto fill = std::min(leaves, maker->leaves);
      const bool buying = side == Side::BUY;
      trades.emplace_back(++tradeId, buying ? id : maker->id,
                          buying ? maker->id : id, maker->price, fill, 0);
      ltp[symbol] = maker->price;
      leaves -= fill;
      maker->leaves -= fill;
      if (maker->leaves == 0) {
        live.erase(maker->id);
        erase(book, maker);
      }
    }
    if (!market && leaves) {
      book.push_back({id, side, price, quantity, leaves, ++arrival});
      live.insert(id);
    }
    const auto filled = quantity - leaves;
    auto status = market ? OrderStatus::REJECTED : OrderStatus::ACCEPTED;
    if (filled) {
      status = leaves ? OrderStatus::PARTIALLY_FILLED : OrderStatus::FILLED;
    }
    return {id, status, filled, leaves, 0};
  }
};

class Replay {
  // The engine borrows pointers into this reserved vector until orders leave
  // the book.
  std::vector<Order> orders;

public:
  MatchingEngine engine;
  std::vector<Trade> trades;
  Order *cancelled = nullptr;

  explicit Replay(std::size_t capacity) {
    orders.reserve(capacity);
    trades.reserve(ordersPerBook);
    std::vector<Instrument> symbols;
    for (Instrument symbol = 0; symbol < INSTRUMENT_REGISTRY_SIZE; ++symbol) {
      symbols.push_back(symbol);
    }
    engine.warmUp(symbols, reserveLive);
  }

  OrderResponse apply(const Command &command) {
    const auto [action, symbol, id, side, price, quantity] = command;
    if (action == Action::Cancel) {
      auto [response, order] = engine.cancel(symbol, id);
      cancelled = order;
      return response;
    }
    if (action == Action::Replace) {
      return engine.modify(symbol, id, price, quantity, trades);
    }
    const auto type =
        action == Action::Market ? OrderType::MARKET : OrderType::LIMIT;
    auto &order = orders.emplace_back(id, side, type, price, quantity, 0);
    return engine.execute(symbol, &order, trades);
  }
};

auto fields(const OrderResponse &response) {
  return std::tie(response.orderId, response.status, response.filledQuantity,
                  response.remainingQuantity);
}

auto fields(const Trade &trade) {
  return std::tie(trade.tradeId, trade.buyOrderId, trade.sellOrderId,
                  trade.price, trade.quantity);
}

class Battle {
  Reference reference;
  Replay replay;
  std::mt19937_64 random;
  std::uint64_t nextId = 1;

public:
  std::vector<Command> tape;
  std::size_t peakLive = 0;
  std::size_t verifiedFills = 0;
  std::size_t maxFills = 0;
  std::size_t rejected = 0;
  std::size_t partial = 0;

  Battle(std::uint64_t seed, std::size_t iterations)
      : replay(iterations * 2 + reserveLive + 32), random(seed) {
    tape.reserve(iterations * 2 + reserveLive + 32);
  }

  void verify(Command command) {
    tape.push_back(command);
    const auto expected = reference.apply(command);
    const auto actual = replay.apply(command);
    const auto quote = replay.engine.bestPrices(command.symbol);
    const auto referenceQuote = reference.best(command.symbol);
    const auto fail = [&](const char *reason) {
      throw std::runtime_error(
          std::string(reason) + " at command " + std::to_string(tape.size()) +
          ", instrument " + std::to_string(command.symbol) + ", order " +
          std::to_string(command.id) + ", action " +
          std::to_string(static_cast<int>(command.action)) + ", price " +
          std::to_string(command.price) + ", quantity " +
          std::to_string(command.quantity));
    };
    if (fields(actual) != fields(expected)) {
      fail("Reply mismatch");
    }
    if (command.action == Action::Cancel) {
      if ((replay.cancelled != nullptr) !=
              (expected.status == OrderStatus::CANCELLED) ||
          (replay.cancelled && replay.cancelled->orderId != command.id)) {
        fail("Wrong cancelled order");
      }
    } else if (replay.trades.size() != reference.trades.size() ||
               !std::equal(replay.trades.begin(), replay.trades.end(),
                           reference.trades.begin(),
                           [](const Trade &a, const Trade &b) {
                             return fields(a) == fields(b);
                           })) {
      fail("Trade mismatch");
    }
    if (quote.bid != referenceQuote.bid || quote.ask != referenceQuote.ask ||
        replay.engine.lastTradedPrice(command.symbol) !=
            reference.ltp[command.symbol]) {
      fail("Book or last traded price mismatch");
    }
    peakLive = std::max(peakLive, reference.size());
    maxFills = std::max(maxFills, reference.trades.size());
    verifiedFills += reference.trades.size();
    rejected += expected.status == OrderStatus::REJECTED;
    partial += expected.status == OrderStatus::PARTIALLY_FILLED;
  }

  void floodAndDrain() {
    const auto buckets = replay.engine.liveOrderIndexBucketCount();
    for (unsigned levelOrder = 0; levelOrder < ordersPerBook; ++levelOrder) {
      for (Instrument symbol = 0; symbol < deepSymbols; ++symbol) {
        const auto side = symbol % 2 ? Side::SELL : Side::BUY;
        verify({Action::Limit, symbol, nextId++, side, 50000 + levelOrder % 32,
                1});
      }
    }
    if (reference.size() != reserveLive ||
        replay.engine.liveOrderIndexBucketCount() != buckets) {
      throw std::runtime_error(
          "Deep-book setup lost orders or grew the reserved index");
    }
    for (Instrument symbol = 0; symbol < deepSymbols; ++symbol) {
      const auto maker = symbol % 2 ? Side::SELL : Side::BUY;
      const auto taker = maker == Side::BUY ? Side::SELL : Side::BUY;
      // A duplicate on another symbol must leave the original book intact.
      verify({Action::Limit, static_cast<Instrument>(symbol + deepSymbols / 2),
              symbol + 1ULL, maker, 50000, 1});
      verify({Action::Replace, symbol, symbol + 1ULL, maker, maxPrice + 1, 2});
      verify({Action::Market, symbol, nextId++, taker, 0, ordersPerBook + 1});
      verify({Action::Cancel, symbol, symbol + 1ULL});
    }
  }

  void mix(std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
      const auto symbol =
          static_cast<Instrument>(random() % INSTRUMENT_REGISTRY_SIZE);
      const auto &book = reference.books[symbol];
      const auto choice = random() % 100;
      const auto side = random() % 2 ? Side::BUY : Side::SELL;
      const auto center = 50000 + symbol * 100;
      const auto price = center - 24 + random() % 49;
      const auto quantity = 1 + random() % 64;
      if (choice < 19) {
        verify({Action::Market, symbol, nextId++, side, 0, quantity});
      } else if (book.empty() || (choice < 65 && book.size() < 128)) {
        verify({Action::Limit, symbol, nextId++, side, price, quantity});
      } else {
        const auto &target = book[random() % book.size()];
        const auto attempt = random() % 20;
        const auto targetSymbol =
            attempt == 0 ? static_cast<Instrument>((symbol + 1) %
                                                   INSTRUMENT_REGISTRY_SIZE)
                         : symbol;
        const auto id = attempt == 1 ? nextId : target.id;
        if (choice < 83 || book.size() >= 128) {
          verify({Action::Cancel, targetSymbol, id});
        } else {
          verify({Action::Replace, targetSymbol, id, side,
                  attempt == 2  ? maxPrice + 1
                  : attempt < 8 ? target.price
                                : price,
                  quantity});
        }
      }
    }
    for (Instrument symbol = 0; symbol < INSTRUMENT_REGISTRY_SIZE; ++symbol) {
      while (!reference.books[symbol].empty()) {
        verify({Action::Cancel, symbol, reference.books[symbol].back().id});
      }
    }
  }
};

std::int64_t percentile(std::vector<Ns> &latencies, unsigned percent) {
  const auto entry = latencies.begin() + (latencies.size() - 1) * percent / 100;
  std::nth_element(latencies.begin(), entry, latencies.end());
  return entry->count();
}

void measure(const std::vector<Command> &tape, std::size_t start,
             std::size_t count) {
  Replay replay(tape.size());
  std::array<std::vector<Ns>, 4> latencies;
  for (auto &samples : latencies) {
    samples.reserve(count);
  }
  std::vector<Ns> sweeps;
  sweeps.reserve(deepSymbols);
  for (std::size_t i = 0; i < start; ++i) {
    const auto &command = tape[i];
    if (command.action == Action::Market) {
      const auto begin = Clock::now();
      replay.apply(command);
      sweeps.push_back(std::chrono::duration_cast<Ns>(Clock::now() - begin));
    } else {
      replay.apply(command);
    }
  }
  const auto first = Clock::now();
  for (std::size_t i = start; i < start + count; ++i) {
    const auto &command = tape[i];
    const auto begin = Clock::now();
    replay.apply(command);
    const auto end = Clock::now();
    latencies[static_cast<std::size_t>(command.action)].push_back(
        std::chrono::duration_cast<Ns>(end - begin));
  }
  const double seconds =
      std::chrono::duration<double>(Clock::now() - first).count();
  std::cout << "mixed_ops_per_second="
            << static_cast<std::uint64_t>(count / seconds);
  const std::array<const char *, 4> names{"limit", "market", "cancel",
                                          "replace"};
  for (std::size_t i = 0; i < names.size(); ++i) {
    if (!latencies[i].empty()) {
      std::cout << ' ' << names[i]
                << "_p99_ns=" << percentile(latencies[i], 99);
    }
  }
  std::cout << " sweep_p50_ns=" << percentile(sweeps, 50) << " sweep_max_ns="
            << std::max_element(sweeps.begin(), sweeps.end())->count() << '\n';
}

} // namespace

int main(int argc, char **argv) try {
  const auto seed = argc > 1 ? std::stoull(argv[1]) : 42;
  const auto iterations = argc > 2 ? std::stoull(argv[2]) : 500000;
  if (argc > 3 || iterations == 0 || iterations > 5000000) {
    throw std::invalid_argument(
        "Usage: engine_battle [seed] [iterations from 1 to 5000000]");
  }

  Battle battle(seed, iterations);
  battle.floodAndDrain();
  const auto start = battle.tape.size();
  battle.mix(iterations);
  std::cout << "seed=" << seed << " mixed_commands=" << iterations
            << " verified_commands=" << battle.tape.size()
            << " verified_fills=" << battle.verifiedFills
            << " peak_live=" << battle.peakLive
            << " max_fills_per_command=" << battle.maxFills
            << " rejected=" << battle.rejected << " partial=" << battle.partial
            << '\n';
  measure(battle.tape, start, iterations);
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';
  return EXIT_FAILURE;
}
