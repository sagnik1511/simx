#include "simx/include/ipc/orderGateway.hpp"
#include "simx/include/matchingEngine.hpp"
#include "simx/include/services/partitionConfig.hpp"
#include "simx/include/services/partitionSnapshot.hpp"
#include "simx/include/services/sessionJournal.hpp"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <optional>
#include <poll.h>
#include <sched.h>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace {

using namespace simx::ipc;

[[noreturn]] void socketError(const char *operation) {
  throw std::system_error(errno, std::generic_category(), operation);
}

class Socket {
public:
  explicit Socket(int fd) : fd_(fd) {
    if (fd < 0) {
      socketError("Open matching gateway control socket");
    }
  }
  Socket(const Socket &) = delete;
  Socket(Socket &&other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  ~Socket() { if (fd_ >= 0) close(fd_); }
  int get() const { return fd_; }

private:
  int fd_;
};

sockaddr_un controlAddress(const char *path) {
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  const auto size = std::strlen(path);
  if (size == 0 || size >= sizeof(address.sun_path)) {
    throw std::invalid_argument("Invalid matching gateway control socket path");
  }
  std::memcpy(address.sun_path, path, size + 1);
  return address;
}

class ControlListener {
public:
  explicit ControlListener(const char *path) : path_(path), socket_(socket(AF_UNIX, SOCK_STREAM, 0)) {
    const auto address = controlAddress(path);
    if (bind(socket_.get(), reinterpret_cast<const sockaddr *>(&address), sizeof(address)) < 0) {
      socketError("Bind matching gateway control socket");
    }
    if (listen(socket_.get(), 1) < 0) {
      const auto error = errno;
      unlink(path_);
      throw std::system_error(error, std::generic_category(), "Listen on matching gateway control socket");
    }
  }
  ~ControlListener() { unlink(path_); }

  Socket acceptPeer() const {
    int fd;
    do {
      fd = accept(socket_.get(), nullptr, nullptr);
    } while (fd < 0 && errno == EINTR);
    return Socket(fd);
  }

private:
  const char *path_;
  Socket socket_;
};

int pollControls(pollfd *peers, nfds_t count) {
  int ready;
  do {
    ready = poll(peers, count, 0);
  } while (ready < 0 && errno == EINTR);
  if (ready < 0) {
    socketError("Check matching gateway control socket");
  }
  // No control data is expected after the descriptor handoff.
  return ready;
}

bool peerClosed(int fd) {
  pollfd peer{fd, POLLIN, 0};
  return pollControls(&peer, 1) != 0;
}

struct LiveOrder {
  LiveOrder(std::uint64_t id, Side side, const OrderCommand &command)
      : order(id, side, OrderType::LIMIT, command.priceTicks, command.quantity,
              command.gatewayReceiveNs),
        participantId(command.participantId), instrumentId(command.instrumentId),
        participantSlot(command.participantSlot) {}

  Order order;
  std::uint32_t participantId;
  Instrument instrumentId;
  simx::ParticipantSlot participantSlot;
};

ResponseStatus responseStatus(OrderStatus status) {
  switch (status) {
  case OrderStatus::ACCEPTED:
  case OrderStatus::MODIFIED: return ResponseStatus::Accepted;
  case OrderStatus::PARTIALLY_FILLED: return ResponseStatus::PartiallyFilled;
  case OrderStatus::FILLED: return ResponseStatus::Filled;
  case OrderStatus::CANCELLED: return ResponseStatus::Cancelled;
  case OrderStatus::REJECTED: return ResponseStatus::Rejected;
  }
  throw std::logic_error("Unknown matching engine response status");
}

struct Quote {
  std::uint64_t bidPrice{};
  std::uint64_t bidQuantity{};
  std::uint64_t askPrice{};
  std::uint64_t askQuantity{};
};

class MatchingWorker {
public:
  MatchingWorker(const std::filesystem::path &ltpDirectory, bool publishMarket,
                 std::vector<Instrument> instruments, simx::PartitionSnapshot *snapshot,
                 simx::SessionJournal *journal)
      : engine_(ltpDirectory), snapshot_(snapshot), journal_(journal) {
    constexpr std::size_t expectedDepth = 4096;
    if (instruments.empty()) {
      instruments.reserve(INSTRUMENT_REGISTRY_SIZE);
      for (Instrument instrument = 0; instrument < INSTRUMENT_REGISTRY_SIZE; ++instrument) {
        instruments.push_back(instrument);
      }
    }
    for (const auto instrument : instruments) {
      if (allowed_[instrument]) {
        throw std::invalid_argument("Duplicate instrument in matching partition");
      }
      allowed_[instrument] = true;
      if (snapshot_) {
        const auto price = engine_.lastTradedPrice(instrument);
        snapshot_->openingPrice(instrument, price);
        if (journal_) {
          journal_->append({simx::JournalKind::Contract, {instrument, price}});
        }
      }
    }
    engine_.warmUp(instruments, expectedDepth);
    liveOrders_.reserve(expectedDepth);
    if (publishMarket) {
      quoteDepth_.emplace(&orderStorage_);
      quoteDepth_->reserve(expectedDepth);
    }
    trades_.reserve(OrderChannel::capacity);
  }

  OrderResult execute(const OrderCommand &command) {
    trades_.clear();
    OrderResult result{};
    result.requestId = command.requestId;
    result.ingressSequence = command.ingressSequence;
    result.orderId = command.orderId;
    result.participantId = command.participantId;
    result.sessionId = command.sessionId;
    result.instrumentId = command.instrumentId;
    result.action = command.action;

    if (command.participantId == 0 || command.instrumentId >= allowed_.size() ||
        !allowed_[command.instrumentId] ||
        (snapshot_ && !snapshot_->matchesParticipant(command.participantSlot, command.participantId))) {
      return reject(result, RejectReason::InvalidCommand);
    }

    switch (command.action) {
    case OrderAction::New:
      return add(command, result);
    case OrderAction::Cancel:
    case OrderAction::Replace:
      return change(command, result);
    }
    return reject(result, RejectReason::InvalidCommand);
  }

  bool publishMarket(const OrderResult &result, MarketDataChannel &market) {
    if (result.status == ResponseStatus::Rejected) {
      return false;
    }

    for (const auto &trade : trades_) {
      MarketData event{};
      event.sequence = ++marketSequence_;
      event.type = MarketEventType::Trade;
      event.eventNs = trade.ts;
      event.instrumentId = result.instrumentId;
      event.price = trade.price;
      event.quantity = trade.quantity;
      market.trySend(event);
    }

    const auto prices = engine_.bestPrices(result.instrumentId);
    Quote quote{};
    if (prices.bid) {
      quote.bidPrice = *prices.bid;
      quote.bidQuantity = quoteVolume(result.instrumentId, Side::BUY, *prices.bid);
    }
    if (prices.ask) {
      quote.askPrice = *prices.ask;
      quote.askQuantity = quoteVolume(result.instrumentId, Side::SELL, *prices.ask);
    }
    auto &previous = lastQuotes_[result.instrumentId];
    if (quote.bidPrice == previous.bidPrice && quote.bidQuantity == previous.bidQuantity &&
        quote.askPrice == previous.askPrice && quote.askQuantity == previous.askQuantity) {
      return !trades_.empty() && commitMarketData(market, marketSequence_, nullptr);
    }
    previous = quote;

    MarketData event{};
    event.sequence = ++marketSequence_;
    event.type = MarketEventType::Quote;
    event.eventNs = result.responseNs;
    event.instrumentId = result.instrumentId;
    event.price = quote.bidPrice;
    event.quantity = quote.bidQuantity;
    event.askPrice = quote.askPrice;
    event.askQuantity = quote.askQuantity;
    if (journal_) {
      journal_->append({simx::JournalKind::Quote, {
          event.sequence, event.eventNs, event.instrumentId, event.price,
          event.quantity, event.askPrice, event.askQuantity}});
    }
    market.trySend(event);
    return commitMarketData(market, marketSequence_, &event);
  }

  void close(const std::filesystem::path &directory, const std::string &date) const {
    engine_.saveClosingPrices(directory, date);
  }

private:
  static OrderResult reject(OrderResult &result, RejectReason reason) {
    result.status = ResponseStatus::Rejected;
    result.rejectReason = reason;
    result.responseNs = nowNano();
    return result;
  }

  static void setOutcome(OrderResult &result, const OrderResponse &response) {
    result.status = responseStatus(response.status);
    result.responseNs = response.ts;
    result.rejectReason = response.status == OrderStatus::REJECTED
                              ? RejectReason::EngineRejected : RejectReason::None;
  }

  std::uint64_t quoteLevel(Instrument instrument, Side side, std::uint64_t price) const {
    return (std::uint64_t{instrument} * 2 + (side == Side::SELL)) * engine_.priceLevels + price;
  }

  void addQuoteVolume(const LiveOrder &entry) {
    if (quoteDepth_ && entry.order.remQuantity != 0) {
      (*quoteDepth_)[quoteLevel(entry.instrumentId, entry.order.side, entry.order.price)] +=
          entry.order.remQuantity;
    }
  }

  void removeQuoteVolume(Instrument instrument, Side side, std::uint64_t price,
                         std::uint64_t quantity) {
    if (quoteDepth_) {
      const auto level = quoteDepth_->find(quoteLevel(instrument, side, price));
      if (level == quoteDepth_->end() || level->second < quantity) {
        throw std::logic_error("Public quote depth does not match resting orders");
      }
      level->second -= quantity;
      if (level->second == 0) {
        quoteDepth_->erase(level);
      }
    }
  }

  std::uint64_t quoteVolume(Instrument instrument, Side side, std::uint64_t price) const {
    const auto quantity = quoteDepth_->at(quoteLevel(instrument, side, price));
    return static_cast<std::uint64_t>(std::min<__uint128_t>(
        quantity, std::numeric_limits<std::uint64_t>::max()));
  }

  void retireFilledCounterparties(const OrderCommand &command, const OrderResult &result) {
    const bool updateSnapshot = snapshot_ && !trades_.empty();
    if (updateSnapshot) {
      snapshot_->beginFills();
    }
    for (const auto &trade : trades_) {
      const auto orderId = result.orderId;
      const auto counterparty = trade.buyOrderId == orderId ? trade.sellOrderId : trade.buyOrderId;
      const auto entry = liveOrders_.find(counterparty);
      if (entry != liveOrders_.end()) {
        const auto &resting = entry->second;
        if (updateSnapshot) {
          const bool aggressorBought = trade.buyOrderId == orderId;
          const auto buyerSlot = aggressorBought ? command.participantSlot : resting.participantSlot;
          const auto sellerSlot = aggressorBought ? resting.participantSlot : command.participantSlot;
          snapshot_->recordFill(trade, result.instrumentId, buyerSlot, sellerSlot);
          if (journal_) {
            const auto buyer = aggressorBought ? result.participantId : resting.participantId;
            const auto seller = aggressorBought ? resting.participantId : result.participantId;
            journal_->append({simx::JournalKind::Trade, {
                trade.tradeId, trade.ts, result.instrumentId, trade.price, trade.quantity,
                buyer, seller, trade.buyOrderId, trade.sellOrderId, result.ingressSequence}});
          }
        }
        removeQuoteVolume(resting.instrumentId, resting.order.side, trade.price, trade.quantity);
        if (resting.order.remQuantity == 0) {
          liveOrders_.erase(entry);
        }
      }
    }
    if (updateSnapshot) {
      snapshot_->endFills();
    }
  }

  OrderResult add(const OrderCommand &command, OrderResult &result) {
    result.orderId = 0;
    if (command.quantity == 0 || (command.side != OrderSide::Buy && command.side != OrderSide::Sell) ||
        (command.kind != OrderKind::Limit && command.kind != OrderKind::Market)) {
      return reject(result, RejectReason::InvalidCommand);
    }

    const auto id = ++nextOrderId_;
    const auto side = command.side == OrderSide::Buy ? Side::BUY : Side::SELL;
    if (command.kind == OrderKind::Market) {
      Order market(id, side, OrderType::MARKET, 0, command.quantity, command.gatewayReceiveNs);
      const auto response = engine_.execute(command.instrumentId, &market, trades_);
      setOutcome(result, response);
      result.orderId = id;
      result.filledQuantity = response.filledQuantity;
      retireFilledCounterparties(command, result);
      return result;
    }

    const auto entry = liveOrders_.try_emplace(id, id, side, command).first;
    const auto response = engine_.execute(command.instrumentId, &entry->second.order, trades_);
    setOutcome(result, response);
    result.orderId = id;
    result.filledQuantity = response.filledQuantity;
    result.workingQuantity = response.remainingQuantity;
    retireFilledCounterparties(command, result);
    if (result.workingQuantity == 0) {
      liveOrders_.erase(entry);
    } else {
      addQuoteVolume(entry->second);
    }
    return result;
  }

  OrderResult change(const OrderCommand &command, OrderResult &result) {
    const auto entry = liveOrders_.find(command.orderId);
    if (entry == liveOrders_.end() || entry->second.instrumentId != command.instrumentId ||
        entry->second.participantId != command.participantId) {
      return reject(result, RejectReason::UnknownOrder);
    }

    const auto &order = entry->second.order;
    result.workingQuantity = order.remQuantity;
    if (command.action == OrderAction::Cancel) {
      const auto response = engine_.cancel(command.instrumentId, command.orderId);
      setOutcome(result, response.first);
      if (response.second != nullptr) {
        removeQuoteVolume(command.instrumentId, order.side, order.price, result.workingQuantity);
        result.workingQuantity = 0;
        liveOrders_.erase(entry);
      }
      return result;
    }

    if (command.quantity == 0) {
      return reject(result, RejectReason::InvalidCommand);
    }
    const auto oldPrice = order.price;
    const auto oldWorkingQuantity = order.remQuantity;
    const auto response = engine_.modify(command.instrumentId, command.orderId, command.priceTicks,
                                         command.quantity, trades_);
    setOutcome(result, response);
    if (response.status != OrderStatus::REJECTED) {
      removeQuoteVolume(command.instrumentId, order.side, oldPrice, oldWorkingQuantity);
      result.filledQuantity = response.filledQuantity;
      result.workingQuantity = response.remainingQuantity;
      retireFilledCounterparties(command, result);
      if (result.workingQuantity == 0) {
        liveOrders_.erase(entry);
      } else {
        addQuoteVolume(entry->second);
      }
    }
    return result;
  }

  // The engine borrows pointers to orders. Destroy its books before the map.
  std::pmr::unsynchronized_pool_resource orderStorage_;
  std::pmr::unordered_map<std::uint64_t, LiveOrder> liveOrders_{&orderStorage_};
  MatchingEngine engine_;
  simx::PartitionSnapshot *snapshot_;
  simx::SessionJournal *journal_;
  std::array<bool, INSTRUMENT_REGISTRY_SIZE> allowed_{};
  std::vector<Trade> trades_;
  std::uint64_t nextOrderId_{};
  std::uint64_t marketSequence_{};
  std::optional<std::pmr::unordered_map<std::uint64_t, __uint128_t>> quoteDepth_;
  std::array<Quote, INSTRUMENT_REGISTRY_SIZE> lastQuotes_{};
};

void notifyMarket(int peer) noexcept {
  const std::uint8_t notification = 1;
  ssize_t size;
  do {
    size = send(peer, &notification, sizeof(notification), MSG_DONTWAIT | MSG_NOSIGNAL);
  } while (size < 0 && errno == EINTR);
  // A full control socket is already readable. A disconnected feed is
  // independent of matching and private order delivery.
}

void runSession(MatchingWorker &worker, const ControlListener &orderListener,
                const ControlListener &responseListener, OrderChannel &orders,
                OrderResponseChannel &responses, MarketDataChannel *market, int marketPeer,
                simx::PartitionSnapshot *snapshot, simx::SessionJournal *journal) {
  const auto responsePeer = responseListener.acceptPeer();
  shareOrderResponseChannel(responsePeer.get(), responses);
  const auto orderPeer = orderListener.acceptPeer();
  shareOrderChannel(orderPeer.get(), orders);
  if (journal) {
    journal->append({simx::JournalKind::Open, {nowNano()}});
  }
  if (snapshot) {
    snapshot->setSessionState(1);
  }

  using Clock = std::chrono::steady_clock;
  constexpr auto controlInterval = std::chrono::microseconds(100);
  auto nextControlCheck = Clock::time_point::min();
  pollfd peers[]{{orderPeer.get(), POLLIN, 0}, {responsePeer.get(), POLLIN, 0}};
  bool ingressClosed = false;
  unsigned emptyPolls = 0;
  for (;;) {
    OrderCommand command;
    if (!orders.tryReceive(command)) {
      if (ingressClosed) {
        break;
      }
      if (++emptyPolls == 64) {
        emptyPolls = 0;
        const auto now = Clock::now();
        if (now >= nextControlCheck) {
          pollControls(peers, 2);
          if (peers[1].revents != 0) {
            // In TCP reply mode the two control sockets can close in either order.
            break;
          }
          ingressClosed = peers[0].revents != 0;
          nextControlCheck = now + controlInterval;
        }
        sched_yield();
      }
      continue;
    }
    emptyPolls = 0;
    const auto result = worker.execute(command);
    if (journal) {
      journal->append({simx::JournalKind::Order, {
          command.ingressSequence, result.responseNs, command.instrumentId, command.participantId,
          command.sessionId, command.requestId, command.orderId, result.orderId,
          static_cast<std::uint64_t>(command.action), static_cast<std::uint64_t>(command.side),
          static_cast<std::uint64_t>(command.kind), command.priceTicks, command.quantity,
          static_cast<std::uint64_t>(result.status), static_cast<std::uint64_t>(result.rejectReason),
          result.filledQuantity, result.workingQuantity, command.gatewayReceiveNs}});
    }
    const bool wakeMarket = market && worker.publishMarket(result, *market);
    bool sent = responses.trySend(result);
    if (wakeMarket) {
      notifyMarket(marketPeer);
    }
    while (!sent) {
      const auto now = Clock::now();
      if (now >= nextControlCheck) {
        if (peerClosed(responsePeer.get())) {
          throw std::runtime_error("Order response consumer disconnected");
        }
        nextControlCheck = now + controlInterval;
      }
      sched_yield();
      sent = responses.trySend(result);
    }
  }
}

void run(const char *orderPath, const char *responsePath, const std::string &date,
         const std::filesystem::path &ltpDirectory, const char *publicPath,
         const char *snapshotPath = nullptr, std::vector<Instrument> instruments = {},
         const std::vector<std::uint32_t> &participants = {}, bool recordHistory = true) {
  if (date.size() != 8 || date.find_first_not_of("0123456789") != std::string::npos) {
    throw std::invalid_argument("Trading date must use YYYYMMDD");
  }
  std::optional<simx::PartitionSnapshot> snapshot;
  std::optional<simx::SessionJournal> journal;
  if (snapshotPath) {
    if (recordHistory) {
      auto journalPath = std::filesystem::path(snapshotPath).replace_extension(".journal");
      journal.emplace(journalPath);
      for (const auto participant : participants) {
        journal->append({simx::JournalKind::Participant, {participant}});
      }
    }
    snapshot.emplace(snapshotPath, date, participants);
  }
  MatchingWorker worker(ltpDirectory, publicPath != nullptr, std::move(instruments),
                        snapshot ? &*snapshot : nullptr, journal ? &*journal : nullptr);
  std::filesystem::create_directories(ltpDirectory);
  auto orders = OrderChannel::create();
  setOrderParticipants(orders, participants);
  auto responses = OrderResponseChannel::create();
  ControlListener responseListener(responsePath);
  ControlListener orderListener(orderPath);
  std::optional<ControlListener> publicListener;
  std::optional<MarketDataChannel> market;
  if (publicPath != nullptr) {
    publicListener.emplace(publicPath);
    market.emplace(MarketDataChannel::create());
  }
  std::cout << "Matching gateway ready" << std::endl;
  std::optional<Socket> publicPeer;
  if (publicListener) {
    publicPeer.emplace(publicListener->acceptPeer());
    shareMarketDataChannel(publicPeer->get(), *market);
  }
  runSession(worker, orderListener, responseListener, orders, responses,
             market ? &*market : nullptr, publicPeer ? publicPeer->get() : -1,
             snapshot ? &*snapshot : nullptr, journal ? &*journal : nullptr);
  worker.close(ltpDirectory, date);
  if (journal) {
    journal->append({simx::JournalKind::Close, {nowNano()}});
    journal->finish();
  }
  if (snapshot) {
    snapshot->setSessionState(2);
  }
}

template <typename Record, typename ReadChannel, typename PrintRecord>
void readChannel(const char *path, ReadChannel receiveChannel, PrintRecord printRecord) {
  Socket peer(socket(AF_UNIX, SOCK_STREAM, 0));
  const auto address = controlAddress(path);
  if (connect(peer.get(), reinterpret_cast<const sockaddr *>(&address), sizeof(address)) < 0) {
    socketError("Connect to matching gateway feed socket");
  }
  auto channel = receiveChannel(peer.get());
  bool closed = false;
  for (;;) {
    Record record;
    while (channel.tryReceive(record)) {
      printRecord(record);
    }
    if (closed) {
      return;
    }
    closed = peerClosed(peer.get());
    sched_yield();
  }
}

void readResponses(const char *path) {
  readChannel<OrderResult>(path, receiveOrderResponseChannel, [](const OrderResult &result) {
    std::cout << result.ingressSequence << ' ' << result.participantId << ' ' << result.requestId
              << ' ' << static_cast<unsigned>(result.action) << ' ' << result.orderId
              << ' ' << static_cast<unsigned>(result.status) << ' '
              << static_cast<unsigned>(result.rejectReason) << ' ' << result.filledQuantity
              << ' ' << result.workingQuantity << ' ' << result.instrumentId << ' '
              << result.responseNs << std::endl;
  });
}

void readMarket(const char *path) {
  readChannel<MarketData>(path, receiveMarketDataChannel, [](const MarketData &event) {
    std::cout << event.sequence << ' ' << static_cast<unsigned>(event.type) << ' '
              << event.instrumentId << ' ' << event.price << ' ' << event.quantity << ' '
              << event.askPrice << ' ' << event.askQuantity << ' ' << event.eventNs << std::endl;
  });
}

} // namespace

int main(int argc, char **argv) try {
  if ((argc == 6 || argc == 7) && std::string_view(argv[1]) == "run") {
    run(argv[2], argv[3], argv[4], argv[5], argc == 7 ? argv[6] : nullptr);
  } else if ((argc == 10 || argc == 11) && std::string_view(argv[1]) == "run-partition") {
    if (argc == 11 && std::string_view(argv[10]) != "--no-journal") {
      throw std::invalid_argument("Expected --no-journal for a history-disabled run");
    }
    const auto instruments = simx::parseIds<Instrument>(argv[8], 0, INSTRUMENT_REGISTRY_SIZE - 1);
    const auto participants = simx::parseIds<std::uint32_t>(
        argv[9], 1, std::numeric_limits<std::uint32_t>::max());
    run(argv[2], argv[3], argv[4], argv[5], argv[6], argv[7], instruments, participants, argc == 10);
  } else if (argc == 3 && std::string_view(argv[1]) == "responses") {
    readResponses(argv[2]);
  } else if (argc == 3 && std::string_view(argv[1]) == "public") {
    readMarket(argv[2]);
  } else {
    std::cerr << "Usage: " << argv[0] << " run ORDER_SOCKET RESPONSE_SOCKET YYYYMMDD LTP_DIR [PUBLIC_SOCKET]\n"
              << "       " << argv[0] << " run-partition ORDER_SOCKET RESPONSE_SOCKET YYYYMMDD "
                 "LTP_DIR PUBLIC_SOCKET SNAPSHOT INSTRUMENT_IDS PARTICIPANT_IDS [--no-journal]\n"
              << "       " << argv[0] << " responses RESPONSE_SOCKET\n"
              << "       " << argv[0] << " public PUBLIC_SOCKET\n";
    return 1;
  }
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';
  return 1;
}
