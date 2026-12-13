#include "simx/include/ipc/orderGateway.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <future>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace simx::ipc;
using Clock = std::chrono::steady_clock;
using Ns = std::chrono::nanoseconds;
constexpr std::size_t symbolCount = 4;
constexpr std::size_t cycleSize = 4;
constexpr std::uint64_t askPrice = 100;

void require(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

std::size_t number(std::string_view text, std::size_t maximum) {
  std::size_t value = 0;
  const auto result =
      std::from_chars(text.data(), text.data() + text.size(), value);
  require(result.ec == std::errc{} && result.ptr == text.data() + text.size() &&
              value > 0 && value <= maximum,
          "Invalid paced workload argument");
  return value;
}

ParticipantCredential credentials(std::size_t id) {
  ParticipantCredential result{};
  result.participantId = static_cast<std::uint32_t>(id);
  result.token.front() = static_cast<std::uint8_t>(id);
  result.token.back() = 119;
  return result;
}

struct Sample {
  Ns replyLatency;
  Ns scheduledLatency;
  Ns sendLag;
  std::uint64_t sequence;
};

struct Workload {
  std::size_t clients;
  std::size_t cycles;
  std::size_t rate;
};

struct ClientRun {
  std::vector<Sample> samples;
  Clock::time_point finished;
};

ClientRun trade(OrderClient &client, std::size_t index, const Workload &load,
                Clock::time_point start) {
  ClientRun run;
  run.samples.reserve(load.cycles * cycleSize);
  std::uint64_t restingOrder = 0;
  std::uint64_t previousSequence = 0;
  for (std::size_t step = 0; step < load.cycles * cycleSize; ++step) {
    const auto slot = step * load.clients + index;
    const auto due = start + Ns(slot * 1'000'000'000ULL / load.rate);
    if (Clock::now() < due) {
      std::this_thread::sleep_until(due);
    }

    const auto symbol =
        static_cast<std::uint16_t>((index + step / cycleSize) % symbolCount);
    const auto request = static_cast<std::uint64_t>(step + 1);
    const auto phase = step % cycleSize;
    auto action = OrderAction::New;
    auto expected = ResponseStatus::Accepted;
    const auto submitted = Clock::now();
    switch (phase) {
    case 0:
      client.submit(
          ClientNewLimitOrder{request, symbol, OrderSide::Buy, 90, 1});
      break;
    case 1:
      action = OrderAction::Replace;
      client.replace(ClientReplaceOrder{request, symbol, restingOrder, 91, 2});
      break;
    case 2:
      action = OrderAction::Cancel;
      expected = ResponseStatus::Cancelled;
      client.cancel(ClientCancelOrder{request, symbol, restingOrder});
      break;
    case 3:
      expected = ResponseStatus::Filled;
      client.submit(ClientNewMarketOrder{request, symbol, OrderSide::Buy, 1});
      break;
    }
    OrderFill fill;
    if (phase == 3) {
      const auto event = client.receiveEvent();
      require(event.type == PrivateEventType::Fill,
              "Expected private execution");
      fill = event.asFill();
    }
    const auto event = client.receiveEvent();
    require(event.type == PrivateEventType::Result,
            "Expected private order result");
    const auto reply = event.asResult();
    run.finished = Clock::now();
    require(reply.requestId == request && reply.instrumentId == symbol &&
                reply.action == action && reply.status == expected &&
                reply.ingressSequence > previousSequence &&
                reply.rejectReason == RejectReason::None,
            "Unexpected mixed-order reply");
    if (phase == 0) {
      require(reply.orderId != 0 && reply.workingQuantity == 1,
              "New limit order did not rest");
      restingOrder = reply.orderId;
    } else if (phase == 1) {
      require(reply.orderId == restingOrder && reply.workingQuantity == 2,
              "Replace returned a different order or working quantity");
    } else if (phase == 2) {
      require(reply.orderId == restingOrder && reply.workingQuantity == 0,
              "Cancel left quantity on the book");
    } else {
      require(reply.filledQuantity == 1 && reply.workingQuantity == 0 &&
                  fill.orderId == reply.orderId &&
                  fill.priceUnits == askPrice && fill.instrumentId == symbol &&
                  fill.quantity == 1,
              "Market order did not fill");
    }
    previousSequence = reply.ingressSequence;
    run.samples.push_back({run.finished - submitted, run.finished - due,
                           submitted - due, reply.ingressSequence});
  }
  return run;
}

Ns percentile(std::vector<Sample> &samples, Ns Sample::*field) {
  auto at = samples.begin() + (samples.size() - 1) * 99 / 100;
  std::nth_element(samples.begin(), at, samples.end(),
                   [&](const Sample &left, const Sample &right) {
                     return left.*field < right.*field;
                   });
  return (*at).*field;
}

} // namespace

int main(int argc, char **argv) try {
  require(argc == 5, "Usage: paced_mixed ORDER_PORT CLIENTS CYCLES_PER_CLIENT "
                     "ORDERS_PER_SECOND");
  const auto port = static_cast<std::uint16_t>(number(argv[1], 65535));
  const Workload load{number(argv[2], 64), number(argv[3], 25000),
                      number(argv[4], 100000)};

  auto maker = OrderClient::login(port, credentials(1));
  for (std::uint16_t symbol = 0; symbol < symbolCount; ++symbol) {
    maker.submit(ClientNewLimitOrder{static_cast<std::uint64_t>(symbol) + 1,
                                     symbol, OrderSide::Sell, askPrice,
                                     load.clients * load.cycles + 1});
    const auto result = maker.receiveEvent();
    require(result.type == PrivateEventType::Result &&
                result.asResult().status == ResponseStatus::Accepted,
            "Maker liquidity was rejected");
  }

  std::vector<OrderClient> clients;
  clients.reserve(load.clients);
  for (std::size_t i = 0; i < load.clients; ++i) {
    clients.push_back(OrderClient::login(port, credentials(i + 2)));
  }

  std::vector<std::future<ClientRun>> runs;
  runs.reserve(load.clients);
  std::promise<Clock::time_point> begin;
  const auto time = begin.get_future().share();
  for (std::size_t i = 0; i < load.clients; ++i) {
    runs.push_back(std::async(std::launch::async, [&, i, time] {
      return trade(clients[i], i, load, time.get());
    }));
  }
  auto makerReader = std::async(std::launch::async, [&] {
    for (std::size_t i = 0; i < load.clients * load.cycles; ++i) {
      const auto event = maker.receiveEvent();
      require(event.type == PrivateEventType::Fill, "Expected maker execution");
      const auto fill = event.asFill();
      require(fill.tradeId == i + 1 && fill.priceUnits == askPrice &&
                  fill.side == OrderSide::Sell && fill.quantity == 1,
              "Unexpected maker execution");
    }
  });
  std::cout << "ready" << std::endl;
  require(std::cin.get() != EOF, "Benchmark runner closed before start");
  const auto start = Clock::now() + std::chrono::milliseconds(50);
  begin.set_value(start);

  std::vector<Sample> combined;
  combined.reserve(load.clients * load.cycles * cycleSize);
  auto finished = start;
  for (auto &pending : runs) {
    auto run = pending.get();
    finished = std::max(finished, run.finished);
    combined.insert(combined.end(), run.samples.begin(), run.samples.end());
  }
  auto sequences = combined;
  std::sort(sequences.begin(), sequences.end(),
            [](const Sample &left, const Sample &right) {
              return left.sequence < right.sequence;
            });
  for (std::size_t i = 0; i < sequences.size(); ++i) {
    require(sequences[i].sequence == symbolCount + i + 1,
            "Partition order sequence has a gap");
  }

  makerReader.get();
  std::cout << "orders,orders_per_second,reply_p99_ns,scheduled_p99_ns,send_"
               "lag_p99_ns\n"
            << combined.size() << ',' << std::fixed << std::setprecision(2)
            << combined.size() /
                   std::chrono::duration<double>(finished - start).count()
            << ',' << percentile(combined, &Sample::replyLatency).count() << ','
            << percentile(combined, &Sample::scheduledLatency).count() << ','
            << percentile(combined, &Sample::sendLag).count() << '\n';
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';
  return 1;
}
