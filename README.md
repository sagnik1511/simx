<h1>
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/brand/banner-dark.svg">
    <img src="docs/assets/brand/banner-light.svg" alt="SIMX · Low-latency exchange simulator" width="1120">
  </picture>
</h1>

SIMX is a low-latency exchange simulator for trading systems and market
research. Run a single matching partition or assign different instruments
to independent partitions. Clients can place and manage orders, subscribe
to live market data, and query account and historical data.

[Quickstart](docs/quickstart.md) · [Client API](docs/api-reference.md) ·
[Architecture](docs/architecture.md) · [Documentation site](https://sagnik1511.github.io/simx/)

## Features

| Area | What SIMX supports |
| --- | --- |
| [Matching](docs/matchingEngine.md) | Price-time priority, limit and market orders, partial fills, cancels, and replaces. |
| [Order entry](docs/api-reference.md) | Authenticated TCP with private replies, plus direct shared-memory access for trusted co-located processes. |
| [Market data](docs/market-data.md) | Separate TCP streams for sequenced trades and best bid and ask quotes, with quote snapshots for recovery. |
| [Partitions and accounts](docs/partition-services.md) | Instrument routing, session prices and traded totals, and authenticated account positions. |
| [History](docs/postgres-history.md) | Journal ingestion and replay for orders, executions, trades, and quotes. |
| [Simulation](sims/sim4.cpp) | Synthetic multi-instrument order flow with opening and closing last-traded prices. |

REST serves reference, account, and historical reads. Clients submit New,
Cancel, and Replace over TCP or shared memory.

## Tech stack

[![C++17 matching engine](https://img.shields.io/badge/C%2B%2B-17-00599C?logo=cplusplus&logoColor=white)](docs/matchingEngine.md)
[![GNU Make build](https://img.shields.io/badge/GNU_Make-build-4D5A68?logo=gnu&logoColor=white)](Makefile)
[![POSIX shared memory and TCP](https://img.shields.io/badge/POSIX-SHM_and_TCP-435878)](docs/api-colo.md)
[![Python 3.12](https://img.shields.io/badge/Python-3.12-3776AB?logo=python&logoColor=white)](requirements-rest.txt)
[![FastAPI REST service](https://img.shields.io/badge/FastAPI-REST-00796B?logo=fastapi&logoColor=white)](docs/api-rest-tcp.md)
[![PostgreSQL history](https://img.shields.io/badge/PostgreSQL-history-336791?logo=postgresql&logoColor=white)](docs/postgres-history.md)
[![Zensical documentation](https://img.shields.io/badge/Zensical-docs-526CFE)](zensical.toml)
[![Docker optional development environment](https://img.shields.io/badge/Docker-optional-146CA6?logo=docker&logoColor=white)](docker-compose.yaml)

| Layer | Technologies |
| --- | --- |
| Matching and exchange services | C++17, GNU Make |
| Order and market data transport | POSIX shared memory, Unix domain sockets, TCP |
| Partition setup and data API | Python 3.12, FastAPI, Uvicorn, psycopg |
| Storage | Native partition journals and PostgreSQL for reference, back-office, and market data |
| Documentation | Zensical, GitHub Actions, GitHub Pages |
| Optional Linux development environment | Docker and Docker Compose |

Dependency pins are in [requirements-rest.txt](requirements-rest.txt) and
[requirements-docs.txt](requirements-docs.txt).

## Getting started

From the repository root, build the native services and run the matching
engine tests. You need a C++17 compiler and GNU Make.

```sh
make
make run-test
```

- [Run a local exchange](docs/quickstart.md) to start one partition, log in, and submit a limit order.
- [Use the client API](docs/api-reference.md) for co-located C++ and REST/TCP examples that submit, replace, and cancel an order.
- [Run configured partitions and REST](docs/partition-services.md) for contract discovery, account data, and PostgreSQL-backed history.

To run the synthetic simulator, use `make run-sims/sim4`. Its local data
and closing snapshots are written under the Git-ignored `data/` directory.

## Performance

See [current performance](docs/performance.md) for measured latency,
throughput, and reproduction commands. The
[optimization history](docs/optimizations.md) records before-and-after tests
and profiles.

## Repository layout

| Path | Contents |
| --- | --- |
| `simx/` | Matching engine, native transport, snapshots, and journal writer |
| `apps/` | Matching worker, order gateway, and market data distributor |
| `services/` | Partition launcher, REST API, ingestion, and SQL schemas |
| `sims/` | Synthetic market simulators |
| `tests/` and `benchmarks/` | Correctness checks, workloads, and performance tests |
| `docs/` | Guides, API reference, diagrams, and [brand assets](docs/branding.md) |

## Project status

The exchange core and synthetic workloads are available today. A
multi-agent reinforcement learning environment remains a longer-term goal.
