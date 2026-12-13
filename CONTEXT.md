# SIMX project context

SIMX is a C++17 simulated exchange with a low-latency, price-time priority matching engine and synthetic market workloads. The in-process engine also runs behind a standalone matching gateway that accepts SHM commands and returns SHM order results.

## Source map

| Area | Source and responsibility |
|---|---|
| Engine API | [simx/simx.hpp](simx/simx.hpp) and [matchingEngine.hpp](simx/include/matchingEngine.hpp) expose execute, cancel, modify, and LTP operations. |
| Matching | [matchingEngine.cpp](simx/src/matchingEngine.cpp) maintains per-instrument books, matches against the best opposing price, and removes orders and empty levels. |
| Order and book types | [ds.hpp](simx/include/ds.hpp) defines orders, responses, trades, price levels, and order locations. [instrRegistry.hpp](simx/include/instrRegistry.hpp) maps numeric instrument IDs to symbols. |
| Local order transport | [orderChannel.hpp](simx/include/ipc/orderChannel.hpp) exposes independent SHM send and receive endpoints. [The transport guide](docs/order-shm.md) describes descriptor handoff and backpressure. |
| Matching gateway | [matching-gateway.cpp](apps/matching-gateway.cpp) owns resting orders, dispatches commands to the engine, and publishes correlated private results and anonymous market data to separate SHM rings. [Run the gateway](docs/matching-gateway.md). |
| Public market distributor | [market-data-distributor.cpp](apps/market-data-distributor.cpp) reads one partition's public SHM stream and serves sequenced TCP updates and quote snapshots. [Public feed guide](docs/market-data.md). |
| Partition configuration and REST | [Partition guide](docs/partition-services.md) covers the launcher, C++ snapshots, contract discovery, and private session positions. |
| PostgreSQL history | [Shared connections and namespaces](services/history_db.py) serve the [ingester](services/history.py) and REST. The [history guide](docs/postgres-history.md) covers native journals, the separate ingester, versioned DDL, and REST reads. |
| Session LTP | [ltp.cpp](simx/src/ltp.cpp) loads opening prices and publishes closing snapshots. [sims/sim4.cpp](sims/sim4.cpp) is the multi-instrument session driver with LTP persistence. |
| Verification | [matching_engine.cpp](tests/matching_engine.cpp) covers order lifecycle and LTP. [engine.cpp](benchmarks/engine.cpp) runs four standard workloads. [benchmarks/compare.py](benchmarks/compare.py) compares a Git baseline with the working tree and adds [depth workloads](benchmarks/depth.cpp). |
| Documentation | [README.md](README.md) describes the project and session workflow. [docs/matchingEngine.md](docs/matchingEngine.md) is the detailed engine guide and contains historical measurements. |

## Engine contract

- Orders use unsigned wire prices and numeric instrument IDs. The fixed range is 0 through 100,000 wire units. An instrument's positive integer tick step determines which prices are accepted and how many slots each book side allocates. The REST price multiplier converts wire units into display prices. Opening LTP feeds the simulator's opening reference price.
- Bids match highest price first and asks lowest price first, with FIFO at each level. Executions use the resting order's price. Limit remainders can rest. Market remainders expire immediately.
- Order IDs must be unique among live orders. Cancel and replace look up the instrument before unlinking. An out-of-range replacement preserves the resting order. An accepted replacement re-enters matching and requeues any resting remainder.
- The engine borrows `Order*` while an order rests. Callers own a reusable `std::vector<Trade>` passed to execute and modify. Each command clears the results and retains capacity. The buffer contains one value per fill. The order response reports unfilled quantity.
- Before trading, `warmUp()` allocates books for selected symbols and reserves the live-order index for a total expected order count. The engine recycles price levels, FIFO entries, active-price entries, and order-index nodes through a session-owned pool. Teardown releases the pool.
- One caller owns engine mutation during a session. The path-taking constructor loads `ltp_latest.csv`, then a local `ltp_seed.csv` if the latest file is unavailable. Missing prices start at zero and produce a startup warning. Only executions update LTP during trading.
- Call `saveClosingPrices()` after the final order. It writes `YYYYMMDD.csv` and makes `ltp_latest.csv` a relative symlink to that snapshot. Instruments without a trade carry forward their opening LTP. A same-day close replaces the same dated snapshot.

## Run from the repository root

| Purpose | Command |
|---|---|
| Build the native partition services and reference library | `make` or `make partition-services` |
| Engine and LTP regression suite | `make run-test` |
| Cross-process SHM order transport | `make run-shm-test` |
| Multi-client TCP order gateway | `make run-gateway-test` |
| End-to-end matching, private TCP replies, market data, and closing LTP | `make run-matching-gateway-test` |
| Public TCP fan-out, snapshots, and gap recovery | `make run-market-data-test` |
| Configured partitions and REST integration | `make run-partition-services-test PYTHON=data/rest-venv/bin/python` after installing REST dependencies |
| Standard single-version benchmark | `make run-benchmark` |
| Compare with the committed baseline | `python3 benchmarks/compare.py 34e73f6` |
| Quick benchmark harness check | `python3 benchmarks/compare.py 34e73f6 --trials 1 --iterations 10000` |
| Build the multi-instrument simulator | `make sims/sim4` |

To exercise open and close with isolated data, build `sim4` and pass a trading date and a temporary LTP directory.

```sh
ltp_scratch=$(mktemp -d)
./bin/sims/sim4 20261212 "$ltp_scratch"
```

Without arguments, `sim4` uses the local calendar date and `data/ltp/`. Use `BIN_DIR` to keep alternate build configurations in separate directories. `make clean` removes the selected build directory.
