# SIMX Matching Engine

See [current engine measurements](performance.md#matching-engine-warmup-and-simulation) for the latest timings. The [matching engine battle test](performance.md#matching-engine-battle-test) checks mixed workloads against a reference book. The benchmarks below also preserve earlier experiments.

## Overview

The SIMX Matching Engine is the exchange core responsible for maintaining a Central Limit Order Book (CLOB), processing orders, matching liquidity, generating trades, and maintaining order state.

The current implementation is designed around:

- Price-time priority
- Fast price-level lookup
- FIFO order execution
- Direct order lookup
- O(1) cancellation/removal once an order location is known
- Low and predictable latency
- Deterministic behavior suitable for simulation and future RL-agent integration

The matching engine is currently being developed as the exchange layer of SIMX. The broader SIMX project will eventually allow multiple RL agents to interact with the exchange.

---

## 1. Supported Order Types

SIMX currently supports:

```cpp
enum class Side {
    BUY = 0,
    SELL = 1
};

enum class OrderType {
    LIMIT = 0,
    MARKET = 1
};
```

### Limit Orders

A limit order specifies a price and quantity.

A limit BUY is executable when:

```text
BUY price >= best ask
```

A limit SELL is executable when:

```text
SELL price <= best bid
```

If the order is not marketable, the remaining quantity rests on the order book.

### Market Orders

Market orders do not specify an execution price.

They consume available liquidity starting from the best available price.

For example:

```text
ASK

101 : 10
102 : 20
103 : 30
```

A market BUY for 45 executes as:

```text
10 @ 101
20 @ 102
15 @ 103
```

---

## 2. Price-Time Priority

The engine follows price-time priority.

For BUY orders:

```text
Higher price
    ↓
Lower price
```

For SELL orders:

```text
Lower price
    ↓
Higher price
```

At the same price level, orders are executed FIFO:

```text
Order A → Order B → Order C
```

A must execute before B, and B before C.

A buy for seven units with a limit of 102 fills the two asks at 101 in
arrival order, then uses two units from the ask at 102. The last ask keeps
three units on the book.

[![Price-time sweep. Seven units buy against A and B at 101 before taking two units from C at 102.](diagrams/price-time-sweep.svg)](diagrams/price-time-sweep.svg)

This is why every `PriceLevel` maintains an ordered FIFO container.

---

## 3. Core Data Structures

The current order book is based on bounded price indexing.

Conceptually:

```text
OrderBook
├── buySide[]
├── sellSide[]
├── buyPrices
└── sellPrices
```

The current design uses:

| Component | Data structure | Purpose |
|---|---|---|
| Buy price levels | `std::vector<PriceLevelPtr>` | Direct lookup by compact slot |
| Sell price levels | `std::vector<PriceLevelPtr>` | Direct lookup by compact slot |
| Active buy slots | `std::pmr::set<uint64_t>` | Highest active bid slot |
| Active sell slots | `std::pmr::set<uint64_t>` | Lowest active ask slot |
| Orders at a price | `std::pmr::list<Order *>` | FIFO + direct erase |
| Order lookup | `std::pmr::unordered_map` | Direct order lookup |
| Order location | `std::pmr::list<Order *>::iterator` | Direct removal |

---

## 4. Price Representation

Wire prices, trades, and last traded prices are unsigned integers in
the 0–100,000 range. Each instrument has a positive integer
`tick_size`. A limit New or Replace must be a multiple of that
step. The book allocates `floor(100,000 / tick_size) + 1` slots
per side and indexes a level by `wire_price / tick_size`.
The active price sets track those same slot indices.

For a five-unit grid and a price multiplier of `"0.01"`:

| Wire price | Book slot | Display price |
| ---: | ---: | ---: |
| 500 | 100 | 5.00 |
| 501 | Rejected | 5.01 |
| 505 | 101 | 5.05 |

That grid has 20,001 slots per side. A one-unit grid has 100,001.
The multiplier is reference data used by clients for display.

---

## 5. PriceLevel

A price level contains all resting orders at one price.

Current structure:

```cpp
struct PriceLevel {
    std::pmr::list<Order *> orders;
};
```

The list provides FIFO ordering:

```text
Price = 100

Order 1
   ↓
Order 2
   ↓
Order 3
   ↓
Order 4
```

The first order in the list is the first order eligible for execution at that price.

---

## 6. Order Location Index

One of the main performance decisions in the engine is maintaining a direct location for every resting order.

The engine uses:

```cpp
struct OrderLocation {
    std::pmr::list<Order *>::iterator position;
    uint16_t instrument;
};

std::pmr::unordered_map<uint64_t, OrderLocation> orderIdx;
```

Conceptually:

```text
orderId
   │
   ▼
orderIdx
   │
   ▼
list iterator
   │
   ▼
exact Order*
```

This avoids scanning an entire price level during cancellation or modification.

---

## 7. Why `std::list`

The original implementation used:

```cpp
std::deque<Order *>
```

for orders at each price level.

The problem was arbitrary order removal.

With a deque, cancellation required:

```text
orderId
   ↓
find order
   ↓
find PriceLevel
   ↓
scan PriceLevel
   ↓
find matching orderId
   ↓
erase
```

As a price level becomes large, this search can become expensive.

The current implementation uses:

```cpp
std::list<Order *>
```

and stores the iterator in `orderIdx`.

Cancellation therefore becomes:

```text
orderId
   ↓
unordered_map
   ↓
iterator
   ↓
list.erase(iterator)
```

No scan through the price-level queue is required.

---

## 8. Adding an Order

When an order becomes resting liquidity, it is inserted into the relevant price level.

Example:

```cpp
auto slot = order->price / book.tickSize;
PriceLevel *priceLevel = book.buySide[slot].get();

auto position =
    priceLevel->orders.insert(
        priceLevel->orders.end(),
        order);

book.buyPrices.insert(slot);

orderIdx[order->orderId] = {
    position
};
```

The important point is that the iterator is obtained at insertion time.

The engine does not need to search for the order later.

---

## 9. Cancelling an Order

Cancellation uses the stored iterator.

Conceptually:

```cpp
auto idx = orderIdx.find(orderId);

if (idx == orderIdx.end()) {
    // order not found
    return;
}

auto position = idx->second.position;

Order *order = *position;

priceLevel->orders.erase(position);

orderIdx.erase(idx);
```

The price level can be recovered using the order's:

```text
order->price
order->side
```

and the price-indexing scheme.

When the price level becomes empty:

```text
PriceLevel
    ↓
empty
    ↓
return PriceLevel to pool
    ↓
array[index] = nullptr
    ↓
remove slot from buyPrices/sellPrices
```

---

## 10. Modifying an Order

A modification may change the price and/or quantity.

If the order changes price, the order must be removed from its old price level and inserted into the new one.

Conceptually:

```text
Old PriceLevel
      │
      ▼
erase(old iterator)
      │
      ▼
New PriceLevel
      │
      ▼
insert(order)
      │
      ▼
store new iterator
```

The `orderIdx` entry must therefore be updated whenever the order moves.

If an order remains at the same price, the implementation can avoid unnecessary price-level movement depending on the modification semantics.

---

[![A rejected replace leaves the original order in place. A valid replace keeps its ID, re-enters matching, and places any remainder at the back of its price level.](diagrams/replace-order.svg)](diagrams/replace-order.svg)

## 11. Matching

The matching engine continuously compares the incoming order against the best opposing price.

For a BUY, the relevant opposing price is the best ask.

For a SELL, the relevant opposing price is the best bid.

The active sets identify the best available slot. Multiply by the integer step to get the wire price:

```cpp
// Best bid
*buyPrices.rbegin() * tickSize

// Best ask
*sellPrices.begin() * tickSize
```

The price level itself is then accessed through the price array.

---

## 12. Matching Within a Price Level

Orders are processed from the front of the FIFO list.

Conceptually:

```cpp
while (!priceLevel->orders.empty()) {

    Order *restingOrder =
        priceLevel->orders.front();

    // Match incoming order
    // against restingOrder

    if (restingOrder->remQuantity == 0) {

        orderIdx.erase(
            restingOrder->orderId);

        priceLevel->orders.pop_front();

        // The caller owns the completed order.
    }
}
```

This preserves price-time priority.

---

## 13. Price Level Cleanup

When the final order at a price level is removed:

```text
PriceLevel
    │
    └── orders.empty()
             │
             ▼
      return PriceLevel to pool
             │
       ┌─────┴─────┐
       ▼           ▼
 buySide[]      sellSide[]
       │           │
       ▼           ▼
 nullptr       nullptr
```

The corresponding active price is also removed:

```cpp
buyPrices.erase(slot);
```

or:

```cpp
sellPrices.erase(slot);
```

This ensures the active-price sets contain only prices with liquidity.

The engine uses one unsynchronized pool for price levels, FIFO entries,
active-price tree nodes, and live-order index nodes. Hot-path removal can
return those allocations to the pool for reuse. The pool acquires chunks
as demand grows and can retain them until engine teardown. Large allocations
such as grown hash bucket arrays use the upstream allocator. The order objects
themselves remain caller-owned.

---

## 14. Best Bid / Best Ask

The engine does not need to continuously maintain separate `bestBidPrice` and `bestAskPrice` variables if the active-price sets are maintained correctly.

Best bid:

```cpp
uint64_t bestBid =
    *buyPrices.rbegin() * tickSize;
```

Best ask:

```cpp
uint64_t bestAsk =
    *sellPrices.begin() * tickSize;
```

The important invariant is:

> If a price level is empty, its price must not remain in the corresponding active-price set.

---

## 15. Order Lifecycle

A typical limit-order lifecycle is:

```text
Incoming Order
      │
      ▼
Price / side validation
      │
      ▼
Check opposing best price
      │
      ├───────────────┐
      │               │
   Crosses        Does not cross
      │               │
      ▼               ▼
   Match          Rest in book
      │               │
      │               ▼
      │          PriceLevel
      │               │
      │          FIFO list
      │               │
      │          orderIdx
      │
      ▼
Remaining quantity?
      │
   ┌──┴──┐
   │     │
  Yes    No
   │     │
   ▼     ▼
Rest    Done
```

---

## 16. Order Status

The engine currently uses:

```cpp
enum class OrderStatus {
    ACCEPTED,
    PARTIALLY_FILLED,
    FILLED,
    CANCELLED,
    MODIFIED,
    REJECTED
};
```

Typical meanings:

| Status | Meaning |
|---|---|
| `ACCEPTED` | Order accepted and resting |
| `PARTIALLY_FILLED` | Some quantity executed, remaining quantity exists |
| `FILLED` | Entire order quantity executed |
| `CANCELLED` | Resting order successfully cancelled |
| `MODIFIED` | Order modification accepted |
| `REJECTED` | Request/order could not be processed |

---

## 17. Trade Generation

A successful match appends a `Trade` value to the caller's result buffer.
Reserve the expected number of fills during warmup and reuse the same buffer
for subsequent commands.

```cpp
std::vector<Trade> fills;
fills.reserve(64);  // Example capacity for the caller's workload.
const auto response = engine.execute(instrument, &order, fills);
```

`execute` and `modify` return an `OrderResponse` and reset the supplied buffer
on each command, including rejected commands. Read or copy any fills you need
before reusing it. The vector can grow when a single order sweeps more makers
than reserved. The response reports unfilled quantity and the vector contains
only completed fills.

Current structure:

```cpp
struct Trade {
    uint64_t tradeId;
    uint64_t buyOrderId;
    uint64_t sellOrderId;
    uint64_t price;
    uint64_t quantity;
    uint64_t ts;
};
```

A trade therefore records:

```text
Trade ID
Buy Order ID
Sell Order ID
Execution Price
Execution Quantity
Timestamp
```

---

# 18. Benchmarking

Use [the warmup benchmark](https://github.com/sagnik1511/simx/blob/main/benchmarks/warmup.cpp) to compare first resting
orders with lazy and preallocated books and to check index growth under
65,536 simultaneous live orders. The benchmark also checks that teardown
releases the book allocations while resting orders remain caller-owned.

The matching engine has been benchmarked using 1M and 10M operation workloads.

The benchmark measures:

- Minimum latency
- Average latency
- P50
- P90
- P95
- P99
- P99.9
- Maximum latency
- Total execution time
- Throughput

Latency is reported in nanoseconds.

The benchmark is primarily useful for A/B comparisons between engine implementations under the same workload and environment.

---

# 19. 10M Benchmark — `std::list + iterator`

The current implementation was benchmarked with 10,000,000 operations on instrument `ALPHA` (ID 0).

## Limit Order Matching

| Metric | Result |
| --- |---:|
| Min latency | 208 ns |
| Average latency | 332.148 ns |
| P50 latency | 333 ns |
| P90 latency | 334 ns |
| P95 latency | 375 ns |
| P99 latency | 417 ns |
| P99.9 latency | 500 ns |
| Max latency | 1,060,375 ns |
| Total time | 8.957 sec |
| Throughput | 1,116,412.691 ops/sec |

## Order Cancel

| Metric | Result |
| --- |---:|
| Min latency | 83 ns |
| Average latency | 192.726 ns |
| P50 latency | 208 ns |
| P90 latency | 209 ns |
| P95 latency | 209 ns |
| P99 latency | 250 ns |
| P99.9 latency | 334 ns |
| Max latency | 1,359,625 ns |
| Total time | 5.922 sec |
| Throughput | 1,688,549.768 ops/sec |

## Order Modify

| Metric | Result |
| --- |---:|
| Min latency | 333 ns |
| Average latency | 476.476 ns |
| P50 latency | 459 ns |
| P90 latency | 500 ns |
| P95 latency | 500 ns |
| P99 latency | 584 ns |
| P99.9 latency | 709 ns |
| Max latency | 2,274,625 ns |
| Total time | 10.940 sec |
| Throughput | 914,104.589 ops/sec |

## Market Order Matching

| Metric | Result |
| --- |---:|
| Min latency | 208 ns |
| Average latency | 337.402 ns |
| P50 latency | 333 ns |
| P90 latency | 375 ns |
| P95 latency | 375 ns |
| P99 latency | 417 ns |
| P99.9 latency | 541 ns |
| Max latency | 2,051,500 ns |
| Total time | 8.871 sec |
| Throughput | 1,127,273.579 ops/sec |

---

# 20. `deque` vs `list + iterator`
The previous implementation used:

```cpp
std::deque<Order *>
```

and searched the price-level queue during arbitrary order removal.

A 10M-operation comparison produced:

| Operation | Metric | `deque + search` | `list + iterator` |
|---|---:|---:|---:|
| Limit | Average | 617.822 ns | ****613.200 ns**** |
| Limit | P99 | 750 ns | ****750 ns**** |
| Limit | P99.9 | 1000 ns | ****959 ns**** |
| Cancel | Average | 426.427 ns | ****358.769 ns**** |
| Cancel | P99 | 500 ns | ****458 ns**** |
| Cancel | P99.9 | 625 ns | ****542 ns**** |
| Modify | Average | 1076.476 ns | ****956.452 ns**** |
| Modify | P99 | 1208 ns | ****1083 ns**** |
| Modify | P99.9 | 1417 ns | ****1375 ns**** |
| Market | Average | 627.838 ns | ****610.447 ns**** |
| Market | P99 | 709 ns | ****708 ns**** |
| Market | P99.9 | ****834 ns**** | 916 ns |

The important observation is that the list implementation provides substantially better cancellation and modification latency without a significant degradation in normal matching latency.

Average improvements:

```text
Cancel:
426.427 ns → 358.769 ns
~15.9% improvement

Modify:
1076.476 ns → 956.452 ns
~11.1% improvement
```

The market-order P99.9 result favored the deque implementation in this particular benchmark, but average market latency remained slightly lower with the list implementation.

For the current workload, `std::list + iterator` is therefore retained.

---

# 21. Realistic Market Simulation

A separate 10M-event simulation was used to evaluate the engine under a dynamic order-book workload.

| Metric | Result |
| --- |---:|
| Events | 10,000,000 |
| Instrument | ALPHA (ID 0) |
| Simulation time | 12.4924 sec |
| Simulation throughput | 800,488.746 events/sec |
| Min latency | 83 ns |
| Average latency | 515.151 ns |
| P50 latency | 334 ns |
| P90 latency | 875 ns |
| P95 latency | 1,125 ns |
| P99 latency | 2,042 ns |
| P99.9 latency | 4,959 ns |
| Max latency | 160,373,500 ns |

## Market Workload

| Metric | Count |
| --- |---:|
| Orders | 8,845,075 |
| Limit orders | 7,634,119 |
| Market orders | 1,210,956 |
| Cancels | 711,012 |
| Modifies | 443,913 |
| Trades | 5,893,113 |
| Traded quantity | 32,977,912 |
| Filled orders | 2,770,892 |
| Partial fills | 129,620 |
| Cancelled orders | 711,012 |
| Resting orders | 1,951,368 |

The simulation sustained approximately 800K events/sec with a median latency of 334 ns and P99 latency of approximately 2.04 µs. The maximum latency is treated as an OS/runtime outlier; percentile latency is more representative for evaluation.

---

# 21.1 Multi-Instrument Simulation — SIM3

SIM3 evaluates the engine across eight independent order books.

| Metric | Result |
| --- |---:|
| Events | 10,000,000 |
| Instruments | 8 |
| Simulation time | 12.9127 sec |
| Simulation throughput | 774,433 events/sec |
| Min latency | 83 ns |
| Average latency | 596.228 ns |
| P50 latency | 334 ns |
| P90 latency | 1,000 ns |
| P95 latency | 1,375 ns |
| P99 latency | 2,792 ns |
| P99.9 latency | 5,958 ns |
| Max latency | 164,966,875 ns |

## Market Workload

| Metric | Count |
| --- |---:|
| Orders | 8,491,258 |
| Limit orders | 7,603,914 |
| Passive limits | 6,755,723 |
| Aggressive limits | 848,191 |
| Market orders | 887,344 |
| Cancels | 886,826 |
| Modifies | 621,916 |
| Trades | 5,252,504 |
| Traded quantity | 29,707,531 |
| Filled orders | 2,434,936 |
| Partial fills | 38,265 |
| Cancelled orders | 886,834 |
| Resting orders | 6,350,610 |

## Per-Instrument Workload

| Instrument | Events | Orders | Resting |
| --- |---:|---:|---:|
| ALPHA | 1,250,611 | 1,061,998 | 301,304 |
| BETA | 1,248,125 | 1,059,231 | 223,282 |
| GAMMA | 1,249,636 | 1,061,055 | 336,655 |
| DELTA | 1,251,326 | 1,062,451 | 172,333 |
| EPSILON | 1,249,606 | 1,061,139 | 356,844 |
| ZETA | 1,248,976 | 1,060,754 | 261,720 |
| ETA | 1,250,744 | 1,062,210 | 125,984 |
| THETA | 1,250,976 | 1,062,420 | 321,311 |

---

# 21.2 Market Simulation — SIM4

SIM4 provides a more complex eight-instrument workload with substantial resting liquidity.
SIM4 moves and quotes in whole slots of each simulated instrument's price
grid. Random shocks still come from the floating-point market model. A
fixed-point remainder carries sub-tick movement forward. At order entry,
the simulator multiplies the slot by the instrument's unsigned tick size
to get the wire price.

The optional third positional argument accepts eight comma-separated
unsigned wire steps in ALPHA through THETA order. Omit it for one-unit
steps. For example:

```sh
make sims/sim4
./bin/sims/sim4 20261213 /tmp/simx-grid-ltp 5,1,1,1,1,1,1,1
```

| Metric | Result |
| --- |---:|
| Events | 10,000,000 |
| Instruments | 8 |
| Simulation time | 12.6354 sec |
| Simulation throughput | 791,428 events/sec |
| Min latency | 42 ns |
| Average latency | 543.311 ns |
| P50 latency | 292 ns |
| P90 latency | 875 ns |
| P95 latency | 1,209 ns |
| P99 latency | 2,667 ns |
| P99.9 latency | 6,542 ns |
| Max latency | 312,617,625 ns |

## Market Workload

| Metric | Count |
| --- |---:|
| Orders | 9,295,903 |
| Limit orders | 8,066,369 |
| Passive limits | 7,099,343 |
| Aggressive limits | 967,026 |
| Market orders | 1,229,534 |
| Cancels | 241,659 |
| Modifies | 462,373 |
| Trades | 4,305,671 |
| Traded quantity | 390,819,597 |
| Filled orders | 4,319,955 |
| Partial fills | 6 |
| Cancelled orders | 241,659 |
| Resting orders | 7,489,917 |

## Per-Instrument Results

| Instrument | Fair | Bid | Ask | Events | Orders | Resting |
| --- |---:|---:|---:|---:|---:|---:|
| ALPHA (ID 0) | 100.00 | 99.00 | 101.00 | 2,018,756 | 1,866,790 | 882,412 |
| BETA (ID 1) | 250.00 | 249.00 | 251.00 | 1,615,701 | 1,518,883 | 837,739 |
| GAMMA (ID 2) | 100.00 | 99.00 | 101.00 | 1,213,746 | 1,110,366 | 594,408 |
| DELTA (ID 3) | 497.00 | 496.00 | 498.00 | 1,110,664 | 1,051,728 | 487,373 |
| EPSILON (ID 4) | 100.00 | 99.00 | 101.00 | 908,812 | 822,733 | 461,823 |
| ZETA (ID 5) | 150.00 | 149.00 | 151.00 | 1,415,573 | 1,319,877 | 684,030 |
| ETA (ID 6) | 800.00 | 799.00 | 801.00 | 707,107 | 675,202 | 299,207 |
| THETA (ID 7) | 100.00 | 99.00 | 101.00 | 1,009,641 | 930,324 | 487,287 |

SIM4 sustained approximately 791K events/sec, with P50 latency of 292 ns, P99 latency of 2.667 µs, and P99.9 latency of 6.542 µs.

---

# 22. Performance Interpretation

The primary purpose of these benchmarks is to compare data-structure and implementation changes.

The most important performance characteristics currently are:

```text
Fast price-level access
Fast order lookup
Fast order removal
Fast FIFO matching
Stable tail latency
```

The maximum latency value should not be treated as representative latency because occasional OS scheduling, allocation, cache, or other system-level events can produce extreme outliers.

For engine comparisons, P50/P95/P99/P99.9 are more useful than a single maximum.

---

# 23. Current Design Decision

The current design is:

```text
Price lookup
    ↓
std::vector indexed by compact slot

Active slots
    ↓
std::pmr::set

FIFO orders
    ↓
std::pmr::list

Order lookup
    ↓
std::pmr::unordered_map

Order position
    ↓
std::pmr::list::iterator
```

The main design objective is:

> Match orders quickly while allowing an arbitrary resting order to be located and removed without scanning its price-level queue.

The current benchmarks support retaining this architecture.

---

# 24. Future Optimization Areas

Potential future work includes:

- Memory usage measurement with large books
- Reducing `std::list` allocation overhead
- Intrusive FIFO order queues
- More efficient active-price management
- Multi-symbol benchmarks
- Larger price ranges
- More realistic order lifetimes
- More realistic cancellation patterns
- Per-operation latency during realistic simulations
- Tail-latency profiling
- Deterministic event replay
- Exchange-level risk checks
- Integration with the SIMX RL environment

The next optimization should be measurement-driven rather than changing data structures purely based on theoretical complexity.

---

# 25. Design Principle

The matching engine should remain simple on the critical path.

The current guiding principle is:

> ****Do not generalize unless it provides a measurable benefit.****

The matching engine is infrastructure for the larger SIMX exchange environment, so performance should ultimately be evaluated not only by individual operation latency but also by the number of complete exchange events the system can process per second.
