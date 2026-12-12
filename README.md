<h1>
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/brand/banner-dark.svg">
    <img src="docs/assets/brand/banner-light.svg" alt="SIMX · Low-latency exchange simulator" width="1120">
  </picture>
</h1>

SIMX is a C++ exchange simulator with a price-time matching engine, private
TCP orders, and a separate sequenced public feed. It supports multiple
partitions with distinct contracts and serves reference, account, and
historical data through FastAPI and PostgreSQL.

- [Run a local partition](docs/quickstart.md)
- [Run configured partitions and REST](docs/partition-services.md)
- [Set up PostgreSQL history and replay](docs/postgres-history.md)
- [Run benchmarks and inspect results](docs/performance.md)
- [Brand assets](docs/branding.md)

## Vision
The long-term goal of SIMX is to create a simulated exchange where multiple RL agents can participate in the same market.

Instead of:

```text
Market Data
↓
RL Agent
↓
Action
↓
Reward
```
SIMX aims for:

```text
                    ┌──────────────┐
                    │   RL Agent   │
                    └──────┬───────┘
                           │
                        Orders
                           │
                           ▼
┌──────────────┐     ┌───────────────┐     ┌──────────────┐
│   RL Agent   │────▶│               │◀────│   RL Agent   │
└──────────────┘     │    SIMX       │     └──────────────┘
                     │   Exchange    │
┌──────────────┐     │               │
│ Market Flow  │────▶│ Order Book +  │
└──────────────┘     │ MatchingEngine │
                     └───────┬───────┘
                             │
                       Trades / State
                             │
                             ▼
                    ┌──────────────────┐
                    │ Agent Observations│
                    │    + Rewards      │
                    └──────────────────┘
```
The market itself becomes part of the environment.

Agents do not simply predict a price.

They ****participate in the market****.

---
## Project Goals
SIMX is being developed around several goals:

- Build a realistic exchange simulation
- Implement a low-latency matching engine
- Maintain a proper central limit order book
- Support multiple market participants
- Allow agents to submit and manage orders
- Allow market participants to interact with each other
- Generate trades and market state from actual order flow
- Provide an environment suitable for reinforcement learning
- Study emergent market behavior
- Benchmark exchange performance under large workloads

---
## Current Status
### Services in the local stack

| Service | Role |
| --- | --- |
| [TCP order gateway](docs/order-gateway.md) | Authenticates participants, accepts orders, and returns private replies. |
| [Matching worker](docs/matching-gateway.md) | Runs one C++ price-time order book engine per partition and exchanges commands and results with the gateway over shared memory. |
| [Public market data distributor](docs/market-data.md) | Streams sequenced trades and quotes over TCP, with quote snapshots for recovery. |
| [Partition launcher](docs/partition-services.md) | Starts the gateway, worker, and distributor for each configured set of contracts. |
| [PostgreSQL history ingester](docs/postgres-history.md) | Replays native partition journals into the reference, back-office, and market-data databases. |
| [FastAPI REST service](docs/partition-services.md#reference-api) | Serves contract routing, LTP and traded totals, and authenticated account activity from PostgreSQL. |

The matching engine currently supports:

- Limit orders
- Market orders
- Buy/Sell sides
- Price-time priority
- FIFO execution
- Partial fills
- Full fills
- Order cancellation
- Order modification
- Trade generation
- Price-level management
- Direct order lookup
- Large order-book simulation

The current matching-engine documentation is maintained separately in:

```text
docs/
└── matchingEngine.md
```

---

## High-Level Architecture

The intended SIMX architecture is:

```text
                         SIMX
                          │
             ┌────────────┴────────────┐
             │                         │
         EXCHANGE                  MARKET
             │                         │
     ┌───────┴────────┐          Market Flow
     │                │               │
Order Management   Matching           │
     │              Engine            │
     │                │               │
     └────────┬───────┘               │
              │                       │
              └───────────┬───────────┘
                          │
                    Order Book
                          │
                       Trades
                          │
              ┌───────────┴───────────┐
              │                       │
          RL Agents             Market Participants
              │                       │
              └───────────┬───────────┘
                          │
                       Rewards
```
---
## Core Components
### 1. Exchange
The exchange is responsible for enforcing the rules of the simulated market.

Responsibilities include:

- Order submission
- Order validation
- Order cancellation
- Order modification
- Matching
- Trade generation
- Order-book maintenance
- Market-state generation

The exchange should behave deterministically given the same sequence of events.

---
### 2. Matching Engine
The matching engine is the latency-sensitive core of SIMX.

It maintains:

```text
BUY BOOK
   │
   ├── Price Levels
   │      └── FIFO Orders
   │
SELL BOOK
   │
   ├── Price Levels
   │      └── FIFO Orders
```
The current implementation uses:

| Component | Data Structure |
|---|---|
| Price levels | `std::array` |
| Active buy prices | `std::set<uint64_t>` |
| Active sell prices | `std::set<uint64_t>` |
| Orders at price | `std::list<Order *>` |
| Order lookup | `std::unordered_map` |
| Order location | Stored `std::list` iterator |
| Price representation | `uint64_t` |

The design is intended to provide:

- Fast price-level access
- Fast best-bid/best-ask lookup
- FIFO execution
- O(1) order removal once the order location is known

See:

```text
docs/matchingEngine.md
```
for detailed matching-engine design and benchmarks.

---
### 3. Market Simulation
The market simulation provides activity around the agents.

It can generate:

- Passive limit orders
- Aggressive limit orders
- Market orders
- Cancellations
- Modifications
- Price movement
- Background liquidity
- External market participants

The purpose is not simply to replay a fixed price series.

The eventual objective is to allow market behavior to emerge from the interaction between participants.

---
### 4. RL Agents
RL agents will interact with SIMX through the exchange interface.

An agent may eventually be able to:

```text
BUY
SELL
CANCEL
MODIFY
MARKET BUY
MARKET SELL
HOLD
```
An agent receives observations describing the current market and submits actions to the exchange.

A simplified interaction loop is:

```text
Observation
     │
     ▼
 RL Agent
     │
     ▼
  Action
     │
     ▼
 SIMX Exchange
     │
     ├── Validate
     ├── Match
     ├── Update Book
     └── Generate Trades
     │
     ▼
 New Market State
     │
     ▼
 Reward
     │
     └───────────────► RL Agent
```
---
## Multi-Agent Market
The long-term objective is to support multiple agents simultaneously.

For example:

```text
             ┌───────────┐
             │  Agent A  │
             └─────┬─────┘
                   │
             ┌─────▼─────┐
             │           │
┌────────────┤   SIMX    ├────────────┐
│            │ Exchange  │            │
│            │           │            │
│            └─────┬─────┘            │
│                  │                  │
▼                  ▼                  ▼
Agent B          Agent C          Agent D
```
All agents interact with the same market.

Therefore an agent's actions can affect:

- Available liquidity
- Execution prices
- Spread
- Market depth
- Inventory
- Volatility
- Other agents' opportunities

This is fundamentally different from an environment where agents independently act on a historical price series.

---
## Market Interaction
SIMX is intended to model the market as an interaction between participants.

A simplified market can contain:

```text
RL Agents
    +
Market Makers
    +
Noise Traders
    +
Background Order Flow
    +
External Market Data
```
These participants collectively generate the order flow observed by the exchange.

The matching engine then determines which orders execute.

---
## Exchange State
The exchange maintains state such as:

```text
Order Book
    │
    ├── Best Bid
    ├── Best Ask
    ├── Bid Depth
    ├── Ask Depth
    ├── Spread
    └── Price Levels
```
Trade state includes:

```text
Trades
    │
    ├── Price
    ├── Quantity
    ├── Timestamp
    ├── Buy Order
    └── Sell Order
```
Agent state can eventually include:

```text
Portfolio
    │
    ├── Cash
    ├── Inventory
    ├── Unrealized PnL
    ├── Realized PnL
    └── Open Orders
```
---
## Performance Philosophy
SIMX is intended to support potentially large numbers of market events and agents.

The matching engine therefore follows a simple principle:

> ****Keep the critical path simple and optimize based on measurement.****

Avoid unnecessary abstraction inside latency-sensitive code.

Performance should be evaluated using:

- Latency
- P50
- P95
- P99
- P99.9
- Throughput
- Memory usage
- Large-book behavior

For the larger SIMX environment, another important metric will eventually become:

```text
Environment steps / second
```
because RL training may require millions or billions of exchange interactions.

---
## Documentation

Read the [documentation home](docs/index.md), [single-partition architecture](docs/architecture.md),
and [local quickstart](docs/quickstart.md). Build and preview the Zensical site
from the repository root.

```sh
python3 -m venv .venv-docs
.venv-docs/bin/python -m pip install -r requirements-docs.txt
.venv-docs/bin/zensical build --clean
.venv-docs/bin/zensical serve
```

The [docs workflow](.github/workflows/docs.yml) builds and publishes the
generated `site/` to GitHub Pages on pushes to `main`. In the
[repository Pages settings](https://github.com/sagnik1511/simx/settings/pages),
set **Build and deployment → Source** to **GitHub Actions**. After the first
successful deployment, open the [SIMX docs](https://sagnik1511.github.io/simx/).

## Local Order Transport

The [SHM order transport](docs/order-shm.md) sends New, Cancel, and Replace
commands between local processes. The [TCP gateway](docs/order-gateway.md)
feeds the ring from multiple clients. The [matching gateway](docs/matching-gateway.md)
consumes commands, calls the engine, and publishes private results and public
trades and quotes on separate rings. The TCP gateway can return the results
to the originating client sessions. The [public TCP distributor](docs/market-data.md)
serves sequenced trades and quotes with snapshot recovery for one matching
partition. Run `make run-market-data-test` for public feed coverage.
Run `make run-matching-gateway-test` for the complete path, or
`make run-shm-test run-gateway-test` for transport tests.

## Opening and Closing Prices

The multi-instrument simulator loads integer last traded prices from
`data/ltp/ltp_latest.csv`, falling back to a local `data/ltp/ltp_seed.csv`.
Both files live in the Git-ignored `data/` directory, which the simulator
creates as needed. The CSV uses a `symbol,price` header. If neither file
exists, every instrument starts at zero. Instruments omitted from the CSV
also start at zero. SIMX logs a startup warning when it defaults missing prices
to zero. The order books start empty.

Run a simulated trading session from the checkout root.

```sh
make run-sims/sim4
```

On normal completion, the session writes `data/ltp/YYYYMMDD.csv` and updates
`ltp_latest.csv` to point to it. Instruments with no trades carry forward
their opening price. A second close for the same date replaces that day's
snapshot. The simulator uses the local calendar date by default. To supply
a trading date and a separate LTP directory, build and run it directly.

```sh
make sims/sim4
./bin/sims/sim4 20261212 data/ltp
```

## Matching Engine Warmup

Before trading, call `MatchingEngine::warmUp(activeInstruments, expectedLiveOrders)`
to allocate empty books for the selected instruments and reserve the live-order
index. `expectedLiveOrders` is the total expected simultaneously across all
books. The index can still grow if live orders exceed the reserved capacity.
`sim4` warms its eight configured instruments and reserves for half its event
budget before starting the timed loop.

To measure the first orders, index growth, and order book teardown locally, run
the [warmup benchmark](benchmarks/warmup.cpp).

```sh
make benchmarks/warmup
./bin/benchmarks/warmup
```

## Matching Engine Benchmark

See the [performance record](docs/performance.md) for reproducible comparisons, profiling results, and observed regressions.

The matching engine has been benchmarked with 10M operations using the current `std::list + iterator` implementation.

| Operation | Average | P99 | P99.9 | Throughput |
|---|---:|---:|---:|---:|
| Limit matching | 332 ns | 417 ns | 500 ns | 1.12M ops/sec |
| Cancel | 193 ns | 250 ns | 334 ns | 1.69M ops/sec |
| Modify | 476 ns | 584 ns | 709 ns | 0.91M ops/sec |
| Market matching | 337 ns | 417 ns | 541 ns | 1.13M ops/sec |

These are local development benchmarks and are primarily useful for comparing implementations under the same environment.

## Realistic Simulation

A 10M-event single-instrument simulation currently sustains approximately **800K events/sec**.

| Metric | Result |
|---|---:|
| Events | 10M |
| Throughput | 800K events/sec |
| Average latency | 515 ns |
| P50 | 334 ns |
| P90 | 875 ns |
| P99 | 2.04 µs |
| P99.9 | 4.96 µs |
| Trades | 5.89M |
| Resting orders | 1.95M |

## Multi-Instrument Simulation

The multi-instrument simulators exercise eight independent order books.

| Simulation | Events | Instruments | Throughput | P50 | P99 | P99.9 |
|---|---:|---:|---:|---:|---:|---:|
| SIM3 | 10M | 8 | 774K events/sec | 334 ns | 2.79 µs | 5.96 µs |
| SIM4 | 10M | 8 | **791K events/sec** | **292 ns** | **2.67 µs** | **6.54 µs** |

SIM4's latest workload included approximately **9.30M orders, 4.31M trades, and 7.49M resting orders**.

The maximum latency observed in these simulations is affected by normal OS/runtime scheduling and is therefore less representative than the percentile measurements.

# Why SIMX?
Traditional trading RL environments often simplify the market into:

```text
price[t]
↓
agent action
↓
price[t+1]
↓
reward
```
SIMX aims to move closer to:

```text
Agent Action
↓
Exchange
↓
Order Book
↓
Matching
↓
Trade
↓
Market State
↓
Agent Reward
```

This makes the environment suitable for studying strategies that depend on:

- Liquidity
- Order-book imbalance
- Spread
- Queue position
- Execution probability
- Market impact
- Inventory
- Adverse selection
- Order placement
- Cancellation
- Timing
- Competition

---
## Development Principles
### 1. Measurement over assumptions
Data structures should be selected based on actual workload measurements.

### 2. Keep the matching path simple
Avoid unnecessary abstraction in latency-sensitive code.

### 3. Determinism
Given the same event stream and initial state, the exchange should produce the same result.

### 4. Separation of concerns
The exchange should remain independent from individual trading strategies.

Agents should interact with the exchange through a well-defined interface.

### 5. Realism where it matters
The goal is not to perfectly reproduce every detail of a real exchange.

The goal is to capture the market mechanics that materially affect agent behavior.

---

## Roadmap

### Matching Engine

- [x] Limit orders
- [x] Market orders
- [x] Price-time priority
- [x] FIFO price levels
- [x] Partial fills
- [x] Full fills
- [x] Cancellation
- [x] Modification
- [x] Trade generation
- [x] Direct order lookup
- [x] Direct order removal
- [x] Active price tracking
- [x] Large-book simulation
- [x] Performance benchmarking
- [x] Active-book warmup and live-order index reservation
- [x] Reusable trade results and pooled order-book and index nodes
- [x] Opening LTP load and closing snapshot publication

### Exchange

The [quickstart](docs/quickstart.md) runs the single-partition path locally.
The [partition guide](docs/partition-services.md) covers configured workers
and the REST layer.

- [x] Live exchange event types for order commands, private results, trades, and quotes
- [x] Order validation for wire format, instrument, order fields, and cancel/replace ownership
- [x] Authenticated multi-client TCP gateway and C++ order client
- [x] Separate shared-memory rings for orders, private results, and public events
- [x] Private replies routed to the originating TCP session
- [x] Sequenced public TCP trade and quote feed with quote snapshot recovery
- [x] End-to-end single-partition tests and [loopback benchmarks](docs/performance.md#full-single-partition-loopback-benchmark)
- [ ] Paced multi-instrument benchmark through the TCP services
- [x] Configured instrument assignment to independent matching workers, with client routing via REST discovery and partition-local feed sequences
- [x] Contract reference REST API for LTP, traded quantity, and daily traded value
- [x] Authenticated REST account view for session fill positions
- [ ] Benchmark multiple matching partitions under concurrent traffic
- [ ] Remote vendor connectivity for orders and market data
- [ ] Persistent account state and cash balances
- [ ] Opening positions and position carry across sessions
- [ ] Fees
- [ ] Risk checks
- [ ] Market participant abstraction for simulation and agents
- [x] Partition event journals and PostgreSQL history for orders, fills, and quotes
- [ ] Recover matching state from a durable event log after a crash

### Market Simulation

- [x] Synthetic order flow with passive and aggressive orders, cancels, and replaces
- [x] Order lifetime modelling through age-aware cancellation
- [x] Dynamic volatility regimes and symbol-specific arrival rates
- [x] Multi-symbol simulation across eight order books in [SIM4](sims/sim4.cpp)
- [ ] Explicit market-maker participants and strategies
- [ ] Noise-trader participants
- [ ] Independent external/background flow sources that submit through the gateway

### RL Environment

- [ ] Agent API
- [ ] Observation model
- [ ] Action model
- [ ] Reward model
- [ ] Multi-agent environment
- [ ] Agent inventory management
- [ ] PnL tracking
- [ ] Training integration
- [ ] Parallel environment execution

### Research

- [ ] Multi-agent competition
- [ ] Emergent market behaviour
- [ ] Market impact
- [ ] Liquidity provision strategies
- [ ] Execution strategies
- [ ] Market making
- [ ] Adversarial strategies
- [ ] Agent specialization
- [ ] Market stability analysis

---
## Project Structure
| Path | Responsibility |
|---|---|
| `simx/include/`, `simx/src/` | Matching engine, order-book types, instrument registry, and opening and closing prices |
| `simx/ipc/`, `simx/services/` | Shared-memory transport, TCP gateway, native snapshots, and journal writer |
| `apps/` | Matching gateway, TCP order gateway, and public distributor entry points |
| `services/`, `services/sql/` | Partition launcher, PostgreSQL connections and ingestion, SQL schemas, and FastAPI endpoints |
| `sims/`, `tests/`, `benchmarks/` | Simulators, integration tests, and benchmark drivers |
| `docs/` | Zensical guides, diagrams, and performance measurements |

From the repository root, `make` builds the native services and reference
library into `bin/`. Subsequent builds reuse objects whose sources,
headers, and build flags are unchanged. Use `make BIN_DIR=bin/debug` to
build independently in another output directory.

Run the PostgreSQL recovery benchmark with Python REST dependencies installed
and `initdb`, `pg_ctl`, and `createdb` on `PATH`. It uses a disposable
cluster and loopback sockets.

```sh
make run-history-battle PYTHON=data/rest-venv/bin/python
```

## Current Focus
The immediate focus is the exchange core:

```text
Order
↓
Order Book
↓
Matching Engine
↓
Trade
↓
Market State
```
The near-term focus is measuring paced multi-instrument traffic through
one and several configured partitions. The participant and agent interface
follows the exchange work.

The eventual target is:

```text
             SIMX EXCHANGE
                   │
       ┌───────────┼───────────┐
       │           │           │
    RL Agent    RL Agent    RL Agent
       │           │           │
       └───────────┼───────────┘
                   │
              Order Flow
                   │
                   ▼
              Order Book
                   │
                   ▼
              Matching
                   │
                   ▼
                Trades
                   │
                   ▼
             New Market State
                   │
                   ▼
              Agent Rewards
```
