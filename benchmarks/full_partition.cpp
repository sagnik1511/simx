#include "simx/include/ipc/orderGateway.hpp"
#include "simx/include/utils/time.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstring>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <memory>
#include <netinet/in.h>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <sys/time.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace simx::ipc;
using Clock = std::chrono::steady_clock;
using Runs = std::vector<std::uint64_t>;

std::uint64_t steadyNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}

void require(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

std::size_t number(std::string_view arg, std::size_t maximum, std::size_t minimum = 1) {
  std::size_t value = 0;
  const auto parsed = std::from_chars(arg.data(), arg.data() + arg.size(), value);
  require(parsed.ec == std::errc{} && parsed.ptr == arg.data() + arg.size() &&
          value >= minimum && value <= maximum, "Invalid port or benchmark workload size");
  return value;
}

class Feed {
public:
  struct Event {
    std::uint8_t type;
    std::uint64_t sequence;
    std::uint64_t epoch;
    std::uint64_t price;
    std::uint64_t quantity;
    std::uint64_t askPrice;
    std::uint64_t askQuantity;
    std::uint64_t receiveSteady;
    std::uint64_t receiveEpoch;
  };

  Feed(std::uint16_t port, std::uint16_t instrument, std::size_t snapshotQuotes)
      : fd_(connectFeed(port)), instrument_(instrument) {
    try {
      const auto begin = next();
      require(begin.type == 3, "Expected a public snapshot");
      for (std::size_t i = 0; i < snapshotQuotes; ++i) {
        const auto quote = next();
        require(quote.type == 4 && quote.sequence == begin.sequence, "Invalid snapshot quote");
      }
      const auto end = next();
      require(end.type == 5 && end.sequence == begin.sequence, "Incomplete snapshot");
      sequence_ = end.sequence;
    } catch (...) {
      close(fd_);
      throw;
    }
  }

  Feed(const Feed &) = delete;
  ~Feed() { close(fd_); }

  Event live(std::uint8_t type) {
    auto event = next();
    require(event.type == type && event.sequence == ++sequence_, "Public feed gap or unexpected event");
    return event;
  }

private:
  static int connectFeed(std::uint16_t port) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
      throw std::system_error(errno, std::generic_category(), "Create public subscriber socket");
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    timeval timeout{10, 0};
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0 ||
        connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) < 0) {
      const int error = errno;
      close(fd);
      throw std::system_error(error, std::generic_category(), "Connect to public feed");
    }
    return fd;
  }

  template <std::size_t Width>
  static std::uint64_t read(const std::uint8_t *data, std::size_t offset) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < Width; ++i) {
      value = (value << 8) | data[offset + i];
    }
    return value;
  }

  void ensure(std::size_t required) {
    while (end_ - start_ < required) {
      if (start_ != 0) {
        end_ -= start_;
        std::memmove(bytes_.data(), bytes_.data() + start_, end_);
        start_ = 0;
      }
      const auto count = recv(fd_, bytes_.data() + end_, bytes_.size() - end_, 0);
      receiveSteady_ = steadyNs();
      receiveEpoch_ = nowNano();
      if (count < 0 && errno == EINTR) {
        continue;
      }
      require(count > 0, "Public TCP read timed out or disconnected");
      end_ += static_cast<std::size_t>(count);
    }
  }

  Event next() {
    ensure(1);
    const auto type = bytes_[start_];
    std::size_t size;
    switch (type) {
    case 1: size = 35; break;
    case 2:
    case 4: size = 51; break;
    case 3:
    case 5: size = 9; break;
    default: throw std::runtime_error("Public feed gap or unknown frame");
    }
    ensure(size);
    const auto *frame = bytes_.data() + start_;
    start_ += size;
    Event event{};
    event.type = type;
    event.sequence = read<8>(frame, 1);
    event.receiveSteady = receiveSteady_;
    event.receiveEpoch = receiveEpoch_;
    if (size >= 35) {
      require(type == 4 || read<2>(frame, 17) == instrument_, "Unexpected instrument in the live feed");
      event.epoch = read<8>(frame, 9);
      event.price = read<8>(frame, 19);
      event.quantity = read<8>(frame, 27);
    }
    if (size == 51) {
      event.askPrice = read<8>(frame, 35);
      event.askQuantity = read<8>(frame, 43);
    }
    return event;
  }

  int fd_;
  std::uint16_t instrument_;
  std::array<std::uint8_t, 16 * 1024> bytes_{};
  std::size_t start_ = 0;
  std::size_t end_ = 0;
  std::uint64_t sequence_ = 0;
  std::uint64_t receiveSteady_ = 0;
  std::uint64_t receiveEpoch_ = 0;
};

ParticipantCredential credentials(std::uint32_t participant) {
  ParticipantCredential credential{participant, {}};
  credential.token[0] = static_cast<std::uint8_t>(participant);
  credential.token.back() = 119;
  return credential;
}

struct PublicTimings {
  Runs clientToTrade, clientToQuote, tradeToReader, quoteToReader;
};

PublicTimings measurePublic(Feed &feed, const std::vector<std::atomic<std::uint64_t>> &sent,
                            std::uint64_t quantityLeft) {
  const auto count = sent.size();
  PublicTimings data{Runs(count), Runs(count), Runs(count), Runs(count)};
  for (std::size_t i = 0; i < count; ++i) {
    const auto trade = feed.live(1);
    require(trade.quantity > 0 && trade.quantity <= count && trade.price == 100,
            "Trade payload differs");
    const auto index = trade.quantity - 1;
    const auto start = sent[index].load(std::memory_order_acquire);
    require(start != 0 && trade.receiveSteady >= start && trade.receiveEpoch >= trade.epoch &&
            data.clientToTrade[index] == 0, "Missing send timestamp, duplicate trade or clock jump");
    data.clientToTrade[index] = trade.receiveSteady - start;
    data.tradeToReader[index] = trade.receiveEpoch - trade.epoch;

    const auto quote = feed.live(2);
    quantityLeft -= trade.quantity;
    require(quote.askPrice == 100 && quote.askQuantity == quantityLeft &&
            quote.receiveSteady >= start && quote.receiveEpoch >= quote.epoch, "Quote payload differs");
    data.clientToQuote[index] = quote.receiveSteady - start;
    data.quoteToReader[index] = quote.receiveEpoch - quote.epoch;
  }
  require(quantityLeft == 1, "Unexpected remaining liquidity");
  return data;
}

void merge(Runs &all, const Runs &samples) {
  all.insert(all.end(), samples.begin(), samples.end());
}

OrderResult receiveResult(OrderClient &client) {
  const auto event = client.receiveEvent();
  require(event.type == PrivateEventType::Result, "Expected an order result");
  return event.asResult();
}

OrderFill receiveFill(OrderClient &client, std::uint16_t instrument,
                      OrderSide side) {
  const auto event = client.receiveEvent();
  require(event.type == PrivateEventType::Fill, "Expected a private fill");
  const auto fill = event.asFill();
  require(fill.priceUnits == 100 && fill.instrumentId == instrument &&
              fill.side == side,
          "Private fill price, instrument or side differs");
  return fill;
}

void printStats(const char *name, Runs &runs) {
  std::sort(runs.begin(), runs.end());
  const auto last = runs.size() - 1;
  std::cout << name << ',' << runs.size() << ',' << runs[last * 50 / 100] << ','
            << runs[last * 99 / 100] << ',' << runs[last * 999 / 1000] << ',' << runs.back() << ",\n";
}

} // namespace

int main(int argc, char **argv) try {
  require(argc == 6 || (argc >= 8 && argc <= 11),
          "Usage: full_partition ORDER_PORT PUBLIC_PORT SENDERS "
          "ORDERS_PER_SENDER SUBSCRIBERS "
          "[INSTRUMENT REPLY_SAMPLES_FILE [PARTICIPANT_OFFSET [MAX_IN_FLIGHT "
          "[slow-maker]]]]");
  const auto orderPort = static_cast<std::uint16_t>(number(argv[1], 65535));
  const auto publicPort = static_cast<std::uint16_t>(number(argv[2], 65535));
  const auto senders = number(argv[3], 64);
  const auto perSender = number(argv[4], 250000);
  const auto count = senders * perSender;
  const auto subscriberCount = number(argv[5], 8);
  const auto instrument = static_cast<std::uint16_t>(
      argc >= 8 ? number(argv[6], INSTRUMENT_REGISTRY_SIZE - 1, 0) : 0);
  const auto snapshotQuotes = argc >= 8 ? 1 : INSTRUMENT_REGISTRY_SIZE;
  const bool includeReplyEpochs = argc >= 9;
  const auto participantOffset = includeReplyEpochs ? number(argv[8], 180, 0) : 0;
  const auto maxInFlight = argc >= 10 ? number(argv[9], 64) : 1;
  const bool slowMaker = argc == 11;
  require(!slowMaker || std::string_view(argv[10]) == "slow-maker",
          "Unknown reader option");
  const std::uint64_t initialQuantity = (static_cast<std::uint64_t>(count) * (count + 1)) / 2
                                        + senders + 1;
  std::vector<std::unique_ptr<Feed>> feeds;
  feeds.reserve(subscriberCount);
  for (std::size_t subscriber = 0; subscriber < subscriberCount; ++subscriber) {
    feeds.push_back(std::make_unique<Feed>(publicPort, instrument, snapshotQuotes));
  }
  auto maker = OrderClient::login(orderPort, credentials(participantOffset + 1));
  maker.submit(ClientNewLimitOrder{1, instrument, OrderSide::Sell, 100, initialQuantity});
  const auto makerOrder = receiveResult(maker);
  require(makerOrder.status == ResponseStatus::Accepted,
          "Resting liquidity was rejected");
  for (auto &feed : feeds) {
    require(feed->live(2).askQuantity == initialQuantity, "Initial quote differs");
  }

  std::vector<OrderClient> clients;
  clients.reserve(senders);
  for (std::size_t i = 0; i < senders; ++i) {
    auto &client = clients.emplace_back(OrderClient::login(orderPort, credentials(participantOffset + i + 2)));
    client.submit(ClientNewMarketOrder{0, instrument, OrderSide::Buy, 1});
    const auto warmupFill = receiveFill(client, instrument, OrderSide::Buy);
    require(receiveResult(client).filledQuantity == 1,
            "Warmup market order was not filled");
    const auto makerFill = receiveFill(maker, instrument, OrderSide::Sell);
    require(warmupFill.tradeId == makerFill.tradeId &&
                makerFill.orderId == makerOrder.orderId,
            "Maker and taker warmup fills differ");
    for (auto &feed : feeds) {
      require(feed->live(1).quantity == 1, "Warmup trade differs");
      require(feed->live(2).askQuantity == initialQuantity - i - 1, "Warmup quote differs");
    }
  }

  std::vector<std::atomic<std::uint64_t>> sent(count);
  for (auto &stamp : sent) {
    stamp.store(0, std::memory_order_relaxed);
  }
  Runs orderToReply(count), engineToReply(count);
  Runs replyEpochs(includeReplyEpochs ? count : 0);
  std::vector<std::future<void>> writers;
  writers.reserve(senders);

  std::cout << "ready" << std::endl;
  require(std::cin.get() != EOF, "Benchmark runner closed before start");
  const auto workloadStart = steadyNs();
  std::vector<std::future<PublicTimings>> readers;
  readers.reserve(subscriberCount);
  for (auto &feed : feeds) {
    readers.push_back(std::async(std::launch::async, [&, feed = feed.get()] {
      return measurePublic(*feed, sent, initialQuantity - senders);
    }));
  }
  Runs makerTimes;
  constexpr std::size_t slowMakerBatch = 1024;
  constexpr auto slowMakerPause = std::chrono::milliseconds(100);
  if (slowMaker) {
    makerTimes.reserve(count);
  }
  auto makerReader = std::async(std::launch::async, [&] {
    for (std::size_t i = 0; i < count; ++i) {
      if (slowMaker && i != 0 && i % slowMakerBatch == 0) {
        std::this_thread::sleep_for(slowMakerPause);
      }
      const auto fill = receiveFill(maker, instrument, OrderSide::Sell);
      if (slowMaker) {
        const auto observed = nowNano();
        require(observed >= fill.eventNs, "Maker fill timestamp differs");
        makerTimes.push_back(observed - fill.eventNs);
      }
      require(fill.tradeId == senders + i + 1 &&
                  fill.orderId == makerOrder.orderId,
              "Maker missed a private fill");
    }
  });
  for (std::size_t client = 0; client < senders; ++client) {
    writers.push_back(std::async(std::launch::async, [&, client] {
      auto &session = clients[client];
      const auto first = client * perSender;
      const auto submit = [&](std::size_t offset) {
        const auto index = first + offset;
        const auto quantity = index + 1;
        const ClientNewMarketOrder order{quantity, instrument, OrderSide::Buy, quantity};
        sent[index].store(steadyNs(), std::memory_order_release);
        session.submit(order);
      };
      auto submitted = std::min(maxInFlight, perSender);
      for (std::size_t n = 0; n < submitted; ++n) {
        submit(n);
      }
      for (std::size_t n = 0; n < perSender; ++n) {
        const auto index = first + n;
        const auto quantity = index + 1;
        const auto fill = receiveFill(session, instrument, OrderSide::Buy);
        const auto reply = receiveResult(session);
        const auto observed = steadyNs();
        const auto observedEpoch = nowNano();
        require(
            reply.requestId == quantity && reply.filledQuantity == quantity &&
                reply.workingQuantity == 0 &&
                reply.status == ResponseStatus::Filled &&
                reply.responseNs <= observedEpoch &&
                fill.orderId == reply.orderId && fill.quantity == quantity &&
                fill.ingressSequence == reply.ingressSequence,
            "Private order result or fill differs");
        orderToReply[index] =
            observed - sent[index].load(std::memory_order_relaxed);
        engineToReply[index] = observedEpoch - reply.responseNs;
        if (includeReplyEpochs) {
          replyEpochs[index] = observedEpoch;
        }
        if (submitted < perSender) {
          submit(submitted++);
        }
      }
    }));
  }
  for (auto &writer : writers) {
    writer.get();
  }
  for (auto &reader : readers) {
    reader.wait();
  }
  const auto workloadEnd = steadyNs();
  makerReader.get();
  const auto elapsedNs = workloadEnd - workloadStart;
  auto publicTimings = readers.front().get();
  for (std::size_t i = 1; i < readers.size(); ++i) {
    const auto samples = readers[i].get();
    merge(publicTimings.clientToTrade, samples.clientToTrade);
    merge(publicTimings.clientToQuote, samples.clientToQuote);
    merge(publicTimings.tradeToReader, samples.tradeToReader);
    merge(publicTimings.quoteToReader, samples.quoteToReader);
  }

  if (argc >= 8) {
    std::ofstream samples(argv[7], std::ios::binary);
    const std::array<std::uint64_t, 2> interval{workloadStart, workloadEnd};
    samples.write(reinterpret_cast<const char *>(interval.data()), sizeof(interval));
    samples.write(reinterpret_cast<const char *>(orderToReply.data()),
                  orderToReply.size() * sizeof(orderToReply.front()));
    if (includeReplyEpochs) {
      samples.write(reinterpret_cast<const char *>(replyEpochs.data()),
                    replyEpochs.size() * sizeof(replyEpochs.front()));
    }
    samples.close();
    require(static_cast<bool>(samples), "Could not write benchmark reply samples");
  }
  if (slowMaker) {
    printStats("slow_maker_fill_delivery", makerTimes);
    std::cout << "slow_maker_pauses," << (count - 1) / slowMakerBatch << '\n';
  }
  printStats("order_to_reply", orderToReply);
  printStats("order_to_public_trade", publicTimings.clientToTrade);
  printStats("order_to_public_quote", publicTimings.clientToQuote);
  printStats("engine_result_to_reply", engineToReply);
  printStats("engine_trade_to_public_trade", publicTimings.tradeToReader);
  printStats("engine_quote_to_public_quote", publicTimings.quoteToReader);
  std::cout << std::fixed << std::setprecision(1)
            << "throughput," << count << ",,,,," << count * 1e9 / elapsedNs << '\n';
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';
  return 1;
}
