#include "simx/simx.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <new>
#include <vector>

namespace {

size_t allocations = 0;
size_t frees = 0;

} // namespace

// Count scalar heap calls from the engine and its standard containers.
void *operator new(size_t size) {
  if (void *pointer = std::malloc(size == 0 ? 1 : size)) {
    ++allocations;
    return pointer;
  }
  throw std::bad_alloc();
}

void operator delete(void *pointer) noexcept {
  if (pointer != nullptr) {
    ++frees;
    std::free(pointer);
  }
}

void operator delete(void *pointer, size_t) noexcept {
  ::operator delete(pointer);
}

namespace {

using Clock = std::chrono::steady_clock;
using Nanoseconds = std::chrono::nanoseconds;
using Timings = std::vector<Nanoseconds::rep>;

void printTimings(const char *label, Timings timings) {
  std::sort(timings.begin(), timings.end());
  const auto last = timings.size() - 1;
  std::cout << label << " | n=" << timings.size() << " | p50=" << timings[last / 2]
            << " ns | p95=" << timings[last * 95 / 100] << " ns | p99="
            << timings[last * 99 / 100] << " ns | max=" << timings.back() << " ns\n";
}

void measureFirstOrders(const std::vector<Instrument> &instruments, bool warm,
                        Timings &firstOrders, Timings &warmups) {
  MatchingEngine engine;
  std::vector<Trade> trades;
  if (warm) {
    const auto start = Clock::now();
    engine.warmUp(instruments, 64);
    warmups.push_back(std::chrono::duration_cast<Nanoseconds>(Clock::now() - start).count());
  }

  for (const Instrument symbol : instruments) {
    Order order{1, Side::BUY, OrderType::LIMIT, 50000, 1, 0};
    const auto start = Clock::now();
    const auto result = engine.execute(symbol, &order, trades);
    firstOrders.push_back(std::chrono::duration_cast<Nanoseconds>(Clock::now() - start).count());
    if (result.status != OrderStatus::ACCEPTED ||
        engine.cancel(symbol, order.orderId).second != &order) {
      std::abort();
    }
  }
}

void measureIndexGrowth(bool reserve) {
  constexpr size_t liveOrders = 65'536;
  std::vector<Order> orders;
  orders.reserve(liveOrders);
  Timings inserts;
  inserts.reserve(liveOrders);
  Timings growth;
  MatchingEngine engine;
  std::vector<Trade> trades;
  // Prepare the book in both runs to isolate growth of the live-order index.
  engine.warmUp({0}, reserve ? liveOrders : 0);

  size_t steadyAllocations = 0;
  for (size_t i = 0; i < liveOrders; ++i) {
    orders.emplace_back(i, Side::BUY, OrderType::LIMIT, 100, 1, 0);
    const auto before = allocations;
    const auto start = Clock::now();
    const auto result = engine.execute(0, &orders.back(), trades);
    const auto elapsed = std::chrono::duration_cast<Nanoseconds>(Clock::now() - start).count();
    const auto orderAllocations = allocations - before;
    if (result.status != OrderStatus::ACCEPTED) {
      std::abort();
    }

    // The first order opens a level and may allocate the initial bucket array.
    // The second establishes the per-insert allocation count at an open level.
    if (i == 0) {
      continue;
    }
    if (i == 1) {
      steadyAllocations = orderAllocations;
    }
    // All measured orders add to the same live level. Extra allocations come
    // from the index growing its bucket array.
    if (orderAllocations > steadyAllocations) {
      growth.push_back(elapsed);
    }
    inserts.push_back(elapsed);
  }

  printTimings(reserve ? "Reserved index inserts" : "Unreserved index inserts", inserts);
  std::cout << "  Observed index growth events: " << growth.size();
  if (!growth.empty()) {
    std::cout << " | max growth latency: " << *std::max_element(growth.begin(), growth.end())
              << " ns";
  }
  std::cout << '\n';
}

bool verifyTeardown() {
  Order bid{1, Side::BUY, OrderType::LIMIT, 100, 1, 0};
  Order ask{2, Side::SELL, OrderType::LIMIT, 101, 1, 0};
  const auto beforeAlloc = allocations;
  const auto beforeFree = frees;
  {
    MatchingEngine engine;
    engine.warmUp({0, 1}, 64);
    std::vector<Trade> trades;
    const auto buy = engine.execute(0, &bid, trades);
    const auto sell = engine.execute(0, &ask, trades);
    if (buy.status != OrderStatus::ACCEPTED || sell.status != OrderStatus::ACCEPTED) {
      return false;
    }
  }
  const auto allocated = allocations - beforeAlloc;
  const auto released = frees - beforeFree;
  std::cout << "Teardown with two resting orders: " << allocated << " allocations, "
            << released << " frees\n";
  return allocated == released;
}

} // namespace

int main() {
  std::vector<Instrument> instruments;
  for (Instrument symbol = 0; symbol < INSTRUMENT_REGISTRY_SIZE; ++symbol) {
    instruments.push_back(symbol);
  }

  Timings lazyFirstOrders;
  Timings warmFirstOrders;
  Timings warmups;
  for (size_t trial = 0; trial < 4; ++trial) {
    if (trial % 2 == 0) {
      measureFirstOrders(instruments, false, lazyFirstOrders, warmups);
      measureFirstOrders(instruments, true, warmFirstOrders, warmups);
    } else {
      measureFirstOrders(instruments, true, warmFirstOrders, warmups);
      measureFirstOrders(instruments, false, lazyFirstOrders, warmups);
    }
  }

  printTimings("First resting order with lazy books", lazyFirstOrders);
  printTimings("First resting order with warmed books", warmFirstOrders);
  printTimings("Warmup of 24 books", warmups);
  measureIndexGrowth(false);
  measureIndexGrowth(true);
  return verifyTeardown() ? 0 : 1;
}
