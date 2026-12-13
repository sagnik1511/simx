---
title: SIMX documentation
---

<div class="simx-hero">
  <div class="simx-hero-text">
    <h1><span class="md-visually-hidden">SIMX documentation</span><span class="simx-hero-wordmark" aria-hidden="true"></span></h1>
    <p>Low-latency exchange simulator</p>
  </div>
  <span class="simx-hero-cube" aria-hidden="true"></span>
</div>

SIMX runs one or more C++ matching partitions with price-time priority.
Each partition has its own private TCP order gateway and sequenced public
feed for trades and best bid/ask quotes. FastAPI serves contract, account,
and historical data from PostgreSQL when history is configured.

[Run one local partition](quickstart.md){ .md-button .md-button--primary }
[Run configured partitions and REST](partition-services.md){ .md-button }

## Guides

| Guide | What it covers |
|---|---|
| [Client API reference](api-reference.md) | Co-located SHM clients, REST discovery, and authenticated TCP order entry |
| [Architecture](architecture.md) | Order, private reply, and public event paths through one partition |
| [Partitions and REST](partition-services.md) | Contract assignments, the launcher, reference data, and private accounts |
| [PostgreSQL history](postgres-history.md) | Schema setup, ingestion, replay, and historical queries |
| [Matching engine](matchingEngine.md) | Order-book structures, price-time priority, fills, and order lifecycle |
| [Matching gateway](matching-gateway.md) | Order dispatch, private results, public events, and closing prices |
| [TCP order gateway](order-gateway.md) | Login, C++ client API, command frames, and private reply format |
| [Shared-memory transport](order-shm.md) | Ring ownership, descriptor handoff, FIFO, and backpressure |
| [Public market data](market-data.md) | TCP subscriptions, wire formats, gaps, and quote snapshot recovery |
| [Current performance](performance.md) | Latest measured latency, throughput, and coverage by service and setup |
| [Optimizations](optimizations.md) | Before/after comparisons, recovery experiments, and profiles |
| [Brand assets](branding.md) | Light and dark banners, cube mark, and favicon |
