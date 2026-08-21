# SIMX Matching Engine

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
| Buy price levels | `std::array` | Direct price indexing |
| Sell price levels | `std::array` | Direct price indexing |
| Active buy prices | `std::set<uint64_t>` | Best bid / active prices |
| Active sell prices | `std::set<uint64_t>` | Best ask / active prices |
| Orders at a price | `std::list<Order *>` | FIFO + direct erase |
| Order lookup | `std::unordered_map` | Direct order lookup |
| Order location | `std::list::iterator` | Direct removal |

---

## 4. Price Representation

Prices are represented using:

```cpp
uint64_t
```

rather than floating-point values.

This allows prices to be scaled into integer units.

For example, a decimal market price can be converted into an integer representation using an appropriate scale.

The current price-level range is:

```cpp
constexpr uint8_t MAX_PRICE_RANGE = 50000;
```

The price-level arrays therefore have:

```cpp
MAX_PRICE_RANGE * 2 + 1
```

entries.

The price index is calculated relative to the configured `startPrice`:

```cpp
uint64_t priceIndex =
    price - startPrice + MAX_PRICE_RANGE;
```

The bounded range allows the engine to access a price level directly instead of searching for it.

---

## 5. PriceLevel

A price level contains all resting orders at one price.

Current structure:

```cpp
struct PriceLevel {
    std::list<Order *> orders;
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
    std::list<Order *>::iterator position;
};

std::unordered_map<uint64_t, OrderLocation> orderIdx;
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
PriceLevel *priceLevel =
    orderBooks[symbol]->buySide[priceIndex];

auto position =
    priceLevel->orders.insert(
        priceLevel->orders.end(),
        order);

orderBooks[symbol]->buyPrices.insert(
    order->price);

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
delete PriceLevel
    ↓
array[index] = nullptr
    ↓
remove price from buyPrices/sellPrices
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

## 11. Matching

The matching engine continuously compares the incoming order against the best opposing price.

For a BUY, the relevant opposing price is the best ask.

For a SELL, the relevant opposing price is the best bid.

The active price sets are used to identify the best available price:

```cpp
// Best bid
*buyPrices.rbegin()

// Best ask
*sellPrices.begin()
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

        delete restingOrder;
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
      delete PriceLevel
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
buyPrices.erase(price);
```

or:

```cpp
sellPrices.erase(price);
```

This ensures the active-price sets contain only prices with liquidity.

---

## 14. Best Bid / Best Ask

The engine does not need to continuously maintain separate `bestBidPrice` and `bestAskPrice` variables if the active-price sets are maintained correctly.

Best bid:

```cpp
uint64_t bestBid =
    *buyPrices.rbegin();
```

Best ask:

```cpp
uint64_t bestAsk =
    *sellPrices.begin();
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

A successful match generates a `Trade`.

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

The current implementation was benchmarked with:

```text
Orders per benchmark : 10,000,000
Symbol               : AAPL
```

## Limit Order Matching

```text
Min latency   : 458 ns
Average       : 613.200 ns
P50 latency   : 584 ns
P90 latency   : 625 ns
P95 latency   : 667 ns
P99 latency   : 750 ns
P99.9 latency : 959 ns
Max latency   : 5049833 ns

Total time    : 17.234 sec
Throughput    : 580250 ops/sec
```

## Order Cancel

```text
Min latency   : 208 ns
Average       : 358.769 ns
P50 latency   : 334 ns
P90 latency   : 375 ns
P95 latency   : 375 ns
P99 latency   : 458 ns
P99.9 latency : 542 ns
Max latency   : 4222292 ns

Total time    : 11.945 sec
Throughput    : 837147 ops/sec
```

## Order Modify

```text
Min latency   : 750 ns
Average       : 956.452 ns
P50 latency   : 917 ns
P90 latency   : 1000 ns
P95 latency   : 1000 ns
P99 latency   : 1083 ns
P99.9 latency : 1375 ns
Max latency   : 47147750 ns

Total time    : 21.476 sec
Throughput    : 465643 ops/sec
```

## Market Order Matching

```text
Min latency   : 458 ns
Average       : 610.447 ns
P50 latency   : 584 ns
P90 latency   : 625 ns
P95 latency   : 667 ns
P99 latency   : 708 ns
P99.9 latency : 916 ns
Max latency   : 6594375 ns

Total time    : 17.212 sec
Throughput    : 580976 ops/sec
```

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
| Limit | Average | 617.822 ns | **613.200 ns** |
| Limit | P99 | 750 ns | **750 ns** |
| Limit | P99.9 | 1000 ns | **959 ns** |
| Cancel | Average | 426.427 ns | **358.769 ns** |
| Cancel | P99 | 500 ns | **458 ns** |
| Cancel | P99.9 | 625 ns | **542 ns** |
| Modify | Average | 1076.476 ns | **956.452 ns** |
| Modify | P99 | 1208 ns | **1083 ns** |
| Modify | P99.9 | 1417 ns | **1375 ns** |
| Market | Average | 627.838 ns | **610.447 ns** |
| Market | P99 | 709 ns | **708 ns** |
| Market | P99.9 | **834 ns** | 916 ns |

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

A separate 10M-event simulation was used to evaluate behavior under a larger and more dynamic order book.

Results:

```text
Events              : 10,000,000

Orders              : 8,845,075
Limit orders        : 7,634,119
  Passive limits    : 6,120,144
  Aggressive limits : 1,513,975
Market orders       : 1,210,956
Cancels             : 711,012
Modifies            : 443,913

Trades              : 5,893,113
Traded quantity     : 32,977,912

Filled orders       : 2,770,892
Partial fills       : 129,620
Cancelled orders    : 711,012
Resting orders      : 1,951,368
```

Latency:

```text
Min latency   : 208 ns
Average       : 1073.310 ns
P50 latency   : 666 ns
P90 latency   : 2250 ns
P95 latency   : 2917 ns
P99 latency   : 4917 ns
P99.9 latency : 12958 ns
Max latency   : 8042000 ns
```

Simulation throughput:

```text
452,951 events/sec
```

The simulation maintained approximately 1.95M resting orders at the reported endpoint.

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
std::array

Active prices
    ↓
std::set

FIFO orders
    ↓
std::list

Order lookup
    ↓
std::unordered_map

Order position
    ↓
std::list::iterator
```

The main design objective is:

> Match orders quickly while allowing an arbitrary resting order to be located and removed without scanning its price-level queue.

The current benchmarks support retaining this architecture.

---

# 24. Future Optimization Areas

Potential future work includes:

- Memory usage measurement with large books
- Custom allocation / memory pools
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

> **Do not generalize unless it provides a measurable benefit.**

The matching engine is infrastructure for the larger SIMX exchange environment, so performance should ultimately be evaluated not only by individual operation latency but also by the number of complete exchange events the system can process per second.
