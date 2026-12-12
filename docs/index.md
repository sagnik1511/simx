# SIMX documentation

SIMX is a C++ exchange simulator with a price-time matching engine, a private
TCP order path, and a separate public market feed. The development build runs
one matching-engine partition. It accepts New, Cancel, and Replace, publishes
trades and best bid/ask quotes, and recovers public quotes with a snapshot
after a sequence gap.

[Run a local session](quickstart.md){ .md-button .md-button--primary }
[View the architecture](architecture.md){ .md-button }

## Guides

| Guide | What it covers |
|---|---|
| [Matching engine](matchingEngine.md) | Order-book structures, price-time priority, fills, and order lifecycle |
| [Matching gateway](matching-gateway.md) | Order dispatch, private results, public events, and closing prices |
| [TCP order gateway](order-gateway.md) | Login, C++ client API, command frames, and private reply format |
| [Shared-memory transport](order-shm.md) | Ring ownership, descriptor handoff, FIFO, and backpressure |
| [Public market data](market-data.md) | TCP subscriptions, wire formats, gaps, and quote snapshot recovery |
| [Performance](performance.md) | Workloads, p99 and throughput measurements, and profiling commands |

The guides describe the current development checkout. Check that your source
revision includes the matching gateway and public distributor before following
the full exchange quickstart.
