# Current performance

Measured December 13, 2026, from the SIMX working tree based on
`ed8d112`. This includes the compact price grid, dense participant slots,
parallel PostgreSQL ingestion, and the opt-in sharded gateway. Use the
[benchmark history](optimizations.md) for comparisons, profiles, and the
reason a change was kept or dropped.

The exchange, load drivers, REST server, and PostgreSQL ran on one Apple M2
with macOS 26.7.3, Apple Clang 21, C++17 `-O2`, Python 3.12, and
PostgreSQL 16.9. TCP tests used loopback. Each result describes its workload
on that host. p99 is the observed 99th percentile for the stated timing
boundary.

## Configured exchange node

Each run used one configured partition, ALPHA, demand-driven market orders,
1,200 measured orders per client, live account snapshots, and local journal
writes. The table reports medians of three trials from the actual partition
launcher. PostgreSQL and REST were outside these runs. Public latency starts
at client submission and includes each subscriber's delivery. For four
subscribers, the public percentiles pool the subscriber observations. The
step-five row uses the same valid raw order price as the step-one row.

| Gateway | Clients | Subscribers | Raw tick step | Orders/s | Reply p99 (ms) | Public trade p99 (ms) | Public quote p99 (ms) | Startup (ms) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Single | 1 | 1 | 1 | 7,025 | 0.20 | 0.21 | 0.21 | 98.9 |
| Single | 34 | 1 | 1 | 9,598 | 4.24 | 4.23 | 4.23 | 88.0 |
| Single | 64 | 1 | 1 | 9,262 | 7.79 | 7.77 | 7.77 | 106.1 |
| Single | 34 | 4 | 1 | 5,195 | 7.97 | 8.12 | 8.12 | 99.2 |
| Sharded | 34 | 1 | 1 | 9,832 | 4.14 | 4.07 | 4.07 | 129.8 |
| Sharded | 64 | 1 | 1 | 9,471 | 8.08 | 7.88 | 7.88 | 101.1 |
| Single | 34 | 1 | 5 | 9,561 | 4.20 | 4.20 | 4.20 | 103.3 |

Startup measures launching the partition service process through its
readiness line, including book warmup and local service handoffs. The cold
session fixture used a new runtime directory each time. The experimental
gateway requires [explicit opt-in](order-gateway.md#experimental-two-worker-gateway).

Per-process CPU under paced load is reported in the next section.

## Paced mixed orders in one partition

One configured partition owned ALPHA, BETA, GAMMA, and DELTA. Each client
cycled through a resting New, Replace, Cancel, and a market New that filled
one lot, switching symbols each cycle. The same partition launcher ran
both gateways with local journal writes, live snapshots, and one public
TCP subscriber. The 20,000 orders/s rows use the latest Python 3.12 runs. The
10,000 orders/s rows come from the preceding Python 3.13 capture. These
trials used local journals without PostgreSQL or REST.

Clients started on staggered absolute schedules and waited for each
reply before sending their next order. Reply p99 starts at actual
submission. Scheduled p99 starts at the intended send time and includes
client scheduling and backlog. Each row is the median of three trials with a
four-second scheduled send window. The gateway variants alternated order within each pair.

[![One order is scheduled at 0 ms, submitted at 1 ms, and answered at 2.5 ms. Send lag is 1 ms, reply latency is 1.5 ms, and schedule-to-reply is 2.5 ms.](diagrams/paced-order-timing.svg)](diagrams/paced-order-timing.svg)

These intervals add for one order. Their p99 values are calculated independently.

| Clients | Offered orders/s | Gateway | Completed orders/s | Reply p99 (ms) | Scheduled p99 (ms) | Send lag p99 (ms) | Gateway CPU |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 34 | 10,000 | Default | 9,999 | 0.31 | 0.98 | 0.80 | 41.7% |
| 34 | 10,000 | Sharded | 9,999 | 0.35 | 1.02 | 0.78 | 52.6% |
| 34 | 20,000 | Default | 9,794 | 5.53 | 4129.21 | 4126.11 | 85.2% |
| 34 | 20,000 | Sharded | 10,177 | 4.28 | 3823.46 | 3820.58 | 120.1% |
| 64 | 10,000 | Default | 9,998 | 1.52 | 1.98 | 1.46 | 45.0% |
| 64 | 10,000 | Sharded | 9,998 | 0.48 | 1.77 | 1.44 | 62.3% |
| 64 | 20,000 | Default | 9,869 | 8.31 | 4062.51 | 4056.30 | 90.6% |
| 64 | 20,000 | Sharded | 9,961 | 9.09 | 3980.14 | 3974.25 | 143.3% |

In the current 20,000 orders/s runs, the completed rate fell short of
the offered load. Scheduled p99 includes the resulting client backlog.

Matching and public distributor CPU at an offered 20,000 orders/s.

| Clients | Gateway | Matching process | Public distributor |
| --- | --- | --- | --- |
| 34 | Default | 55.2% | 34.8% |
| 34 | Sharded | 55.3% | 34.1% |
| 64 | Default | 59.0% | 35.3% |
| 64 | Sharded | 52.5% | 30.4% |

Each service CPU figure sums its thread CPU and divides by elapsed
driver wall time. A full core is 100%. Throughput counts completed test
orders from the common scheduled start through the final reply. Each
trial verified every private reply, contiguous ingress sequences across
clients, the initial public snapshot, and the expected one-lot trades
by symbol with uninterrupted public sequencing through the final trade.

## Matching engine, warmup, and simulation

The engine harness ran ten million timed operations per case on ALPHA,
three times. Latencies cover the selected engine call. Loop throughput
includes setup and fixture work around the timed call. At tens of
nanoseconds, clock granularity matters.

| Engine workload | p50 (ns) | p99 (ns) | Harness ops/s |
| --- | --- | --- | --- |
| Limit match | 83 | 125 | 3.98 M |
| Cancel | 83 | 84 | 5.42 M |
| Modify | 125 | 125 | 3.55 M |
| Market match | 83 | 125 | 4.07 M |
| Resting add + cancel pair | 75 | 79 | — |
| 16-fill market sweep | 875 | 958 | — |

Add + cancel uses batches of 256 against 8,192 resting orders. The 16-fill
sweep times the taker with book setup outside the timed interval.

Warming 24 books took **0.44 ms p50**. First resting order
p99 was **2.33 µs** with warmed books and **263 µs**
with lazy allocation. The reserved index showed zero growth events
over 65,535 inserts.

Each `sim4` synthetic session processed ten million events across eight
instruments and published a dated closing price file through `ltp_latest.csv`.
The heterogeneous session used raw tick steps 5, 2, 10, 1, 5, 2, 10, and 5
in simulator instrument order. Each row represents one session and the tick
grid can change the mix of fills.

| Tick grid | Elapsed (s) | Events/s | Event p99 (µs) |
| --- | --- | --- | --- |
| All steps 1 | 10.95 | 913,624 | 4.83 |
| Heterogeneous steps | 10.79 | 926,648 | 4.46 |

### Matching engine battle test

The matching engine was checked against a scan-based reference book. Each
trial built 65,536 live orders across 16 books, swept both sides with up to
4,096 fills per command, then ran 500,000 mixed limit, market, cancel, and
replace commands across all 24 symbols. The checks covered price-time
priority, fills, order responses, top of book, and last traded prices.
The reserve held through the deep-order burst. In the three current trials,
median mixed throughput was **6.78 million commands/s**.
Median per-trial sweep p50 was **312.2 µs** and the largest
observed sweep was **725.0 µs**.

#### 4,096-fill sweep profile and rerun

In the earlier paired clock experiment, the initial run recorded one sweep
at 645 µs. On a repeating fixture with 4,096 resting orders per symbol,
macOS `sample` attributed 81% of
1,644 baseline samples inside the taker call to per-fill wall-clock
reads and 11% to erasing filled order IDs from the index. The engine
now reads epoch nanoseconds through `clock_gettime_nsec_np(CLOCK_REALTIME)`
on macOS, retaining an independent wall-clock read for every trade and
order response. Other platforms use the C++ system clock. The direct
API reduced the median time per clock read from 16.7 to 11.6 ns in a tight
loop. Clock reads still accounted for about 80% of samples inside the
optimized taker call.

The release comparison used six alternating before/after pairs with
matched seeds on the Apple M2. Both builds verified 3,394,126 commands
and 1,626,698 fills. The table reports medians across trials. The sweep
maximum row takes the median of each trial's maximum of 16 sweeps.

| Matching engine measure | Before | After | Change |
| --- | ---: | ---: | ---: |
| 4,096-fill sweep p50 | 295.9 µs | 228.8 µs | −22.7% |
| 4,096-fill sweep trial maximum | 849.8 µs | 531.6 µs | −37.4% |
| Mixed throughput | 10.47 M commands/s | 10.95 M commands/s | +4.6% |
| Limit New p99 | 208.5 ns | 208 ns | −0.2% |
| Market New p99 | 209 ns | 209 ns | 0% |
| Cancel p99 | 125 ns | 125 ns | 0% |
| Replace p99 | 208 ns | 208 ns | 0% |

[![Six paired trials. After the clock change, the median 4,096-fill sweep fell in five trials and the maximum fell in all six. A separate baseline probe took 22.91 ms elapsed and 1.68 ms of thread CPU.](diagrams/deep-sweep-pairs.svg)](diagrams/deep-sweep-pairs.svg)

The highest battle-test sweep was 1,148 µs before and 601 µs after.
The median sweep improved in five of six pairs, and the per-trial
maximum improved in all six. The mixed-order timings include harness
dispatch and New order construction. Throughput also includes sampling.
Gateway, SHM, journal, and database work were outside the test. The
separate ten-million-operation microbenchmarks for that experiment improved
in median throughput for all four workloads.

A separate diagnostic timed 4,096 sweeps per build with both a monotonic
clock and a thread CPU clock. Its pooled CPU p99 was 596 µs before and
320 µs after, with tail improvements in two of four run pairs. The
baseline's worst wall-time sweep took 22.91 ms with 1.68 ms of thread
CPU, showing that some wall-time outliers include substantial time off CPU.
The original 645 µs observation had no thread-CPU measurement, so its
individual cause is unknown.

The matching-engine regression suite passed 148 checks, including
trade and reply timestamps against the epoch clock. A separate ASan/UBSan
battle run verified 165,659 commands without a diagnostic.

Generate the battle test with `make benchmarks/engine_battle` and run
`bin/benchmarks/engine_battle SEED 500000` for seeds 42, 1729, and 8675309.
The raw paired outputs, sampling reports, and diagnostic source are in
the ignored `data/benchmarks/deep-sweep-20261213/` directory.

## SHM and TCP ingress

Two processes exchanging 64-byte records through the command and reply
rings had an echo RTT of **250 ns p50** and **291 ns p99** (trial p99 range
250–417 ns). With 256 round trips in flight, the median was **14.4 million
round trips/s**. Each of the three trials verified 100,000 samples per
mode. The echo uses polling and carries no matching or socket I/O.

The TCP-only gateway test ends at the consumer's read of the order SHM ring.
The persistent and burst workloads mix New, Cancel, and Replace. The
fresh-connection probe includes TCP connection, authentication, and first
order delivery. Private replies and matching are outside these timings.

| TCP ingress workload | Client → SHM p99 (µs) | Gateway stamp → SHM p99 (µs) | Orders/s | Trials |
| --- | --- | --- | --- | --- |
| One persistent connection | 134.2 | 12.83 | 13,470 | 3 |
| 24-client burst | 825.8 | 8.33 | 638,602 | 3 |
| New connection, login, first order | 497.5 | 3.67 | 2,567 | 1 |

## Journaling, PostgreSQL, and recovery

The pipeline comparison used two runs per workload and mode, each with
2,000 orders per sender and one subscriber per partition. Fill-to-REST p99
includes polling and pagination. The REST observer polls every 20 ms after
a short page.

| Partitions × clients each | History mode | Reply p99 (µs) | Orders/s | Fill → REST p99 (ms) |
| --- | --- | --- | --- | --- |
| 1 × 1 | History off | 255.5 | 6,669 | — |
| 1 × 1 | Journal only | 259.1 | 5,831 | — |
| 1 × 1 | PostgreSQL | 303.2 | 5,758 | 87.8 |
| 2 × 4 | History off | 1799.9 | 9,218 | — |
| 2 × 4 | Journal only | 1110.7 | 9,260 | — |
| 2 × 4 | PostgreSQL | 2784.5 | 8,733 | 195.1 |

Each recovery row represents one run. The latest run used 34 ALPHA, 33 BETA,
and 33 GAMMA clients with raw tick steps 5, 2, and 10. The 34-client row
comes from the preceding capture. Each run stops PostgreSQL for
about three seconds and the ingester for about 1.5 seconds during trading.
Catch-up is measured from the last private reply until the last fill is
observed through REST. The one-partition run used 6,500 orders per client
to keep trading active across both faults. A shorter preliminary run
finished before the ingester fault and is retained with the raw logs.

| Setup | Verified fills | Orders/s | Reply p99 (ms) | Fill → REST p99 (s) | Catch-up (s) | Replay (s) |
| --- | --- | --- | --- | --- | --- | --- |
| 1 partition, 34 clients | 221,000 | 24,728 | 2.44 | 5.88 | 3.68 | 2.83 |
| 3 partitions, 100 clients | 220,000 | 9,955 | 26.16 | 10.41 | 7.81 | 9.09 |

Both runs verified exact replay from zero across all nine PostgreSQL tables.
The latest run also verified all 220,000 measured public trades and quotes.
The exchange, load drivers, and history stack shared the same host during
the outages and catch-up.

## REST request performance

After the three-partition recovery and replay, a single FastAPI server
queried the settled PostgreSQL history from that run. Each cell comes from
320 requests per endpoint and concurrency level over persistent HTTP
connections. Request latency covers the complete HTTP response body.
Throughput is aggregate across the listed clients. This workload isolates
steady reads from active journal ingestion.

| REST workload | 1 client p99 (ms) | 1 client req/s | 8 clients p99 (ms) | 8 clients req/s |
| --- | --- | --- | --- | --- |
| partition routing | 24.13 | 187 | 84.74 | 388 |
| contracts | 16.61 | 118 | 115.14 | 302 |
| account | 15.83 | 111 | 330.70 | 143 |
| trade page 1000 | 37.17 | 73 | 78.51 | 169 |
| quote page 1000 | 21.32 | 78 | 80.10 | 145 |
| order history page 1000 | 91.78 | 17 | 596.48 | 20 |
| execution history page 1000 | 53.04 | 28 | 396.15 | 32 |

The native service snapshot reader, including file open and mapping,
measured **25.6 µs p50** and **35.1 µs p99** over 2,000 reads of a closed
partition for one participant.

## Coverage and remaining measurements

| Area | Coverage in this snapshot |
|---|---|
| Engine and session lifecycle | In-process matching, the 24-symbol engine battle test, sweeps, warmup, LTP rollover, and the eight-symbol `sim4` workload. |
| Live order paths | SHM round trip, TCP ingress and fresh login, configured single-loop and opt-in sharded gateways, plus paced mixed orders and private replies across four symbols. |
| Public market data | End-to-end trade and quote timing with one and four subscribers. The drivers verified initial snapshots and contiguous live sequences. Separate integration tests cover recovery after a gap. |
| History and API | History-off, journal-only, and PostgreSQL modes, replay and outage catch-up, representative REST routes, and native snapshot reads. |
| Still to measure | Dedicated hosts and real network conditions, public gap-to-snapshot duration, and REST request latency during active ingestion. The older simulator variants have no current timing here. |

The load drivers verified private replies and public event sequencing. The
recovery workload also reconciled PostgreSQL history and account positions.
Gateway session limits and file-descriptor recovery have separate correctness tests.

## Reproduce and refresh

```sh
make partition-services order-transport-sharded benchmark benchmarks/depth \
  benchmarks/warmup benchmarks/gateway_latency benchmarks/full_partition sims/sim4
make run-benchmark run-gateway-benchmark
make partition-services order-transport-sharded benchmarks/paced_mixed
python3 -B benchmarks/paced_mixed.py bin --clients 34 64 --rates 20000 --seconds 4 --trials 3
data/rest-venv/bin/python -B benchmarks/history_pipeline.py bin \
  --workloads 1x1 2x4 --orders 2000 --trials 2 --poll-ms 20
data/rest-venv/bin/python -B benchmarks/history_battle.py bin
```

Raw outputs and the supplemental SHM, configured-node, and REST probes
are in the ignored `data/benchmarks/all-services-20261213/` directory.
The earlier one-partition recovery results are archived
in `data/benchmarks/current-performance-20261213/`. Individual 10,000
orders/s trials are in `data/benchmarks/paced-mixed-20261213/trials.jsonl`.
When refreshing this page, keep the workload and timing boundary
alongside each number. Keep before/after experiments in the
[benchmark history](optimizations.md).
