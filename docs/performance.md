# Current performance

Measured December 13, 2026, from the SIMX working tree based on
`f1d7de2`. This includes dense participant slots, parallel PostgreSQL
ingestion, and the opt-in sharded gateway. Use the
[benchmark history](optimizations.md) for comparisons, profiles, and the
reason a change was kept or dropped.

The exchange, load drivers, REST server, and PostgreSQL ran on one Apple M2
with macOS 26.7.3, Apple Clang 21, C++17 `-O2`, Python 3.12, and
PostgreSQL 16.9. TCP tests used loopback. Each result describes its workload
on that host. p99 is the observed 99th percentile for the stated timing
boundary.

## Configured exchange node

The default gateway delivered **23,823 orders/s** at 34 clients with **1.74 ms** private reply p99.

Each run used one configured partition, ALPHA, demand-driven market orders,
1,200 measured orders per client, live account snapshots, and local journal
writes. The table reports medians of three trials from the actual partition
launcher. PostgreSQL and REST were outside these runs. Public latency starts
at client submission and includes each subscriber's delivery. For four
subscribers, the public percentiles pool the subscriber observations.

| Gateway | Clients | Subscribers | Orders/s | Reply p99 (ms) | Public trade p99 (ms) | Public quote p99 (ms) | Startup (ms) |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Single | 1 | 1 | 9,703 | 0.14 | 0.15 | 0.15 | 51.5 |
| Single | 34 | 1 | 23,823 | 1.74 | 1.72 | 1.72 | 51.2 |
| Single | 64 | 1 | 24,230 | 3.28 | 3.16 | 3.16 | 51.1 |
| Single | 34 | 4 | 14,475 | 2.71 | 2.77 | 2.77 | 51.9 |
| Sharded | 34 | 1 | 27,514 | 1.70 | 1.64 | 1.64 | 54.7 |
| Sharded | 64 | 1 | 27,776 | 3.19 | 3.13 | 3.13 | 51.1 |

Startup measures launching the partition service process through its
readiness line, including book warmup and local service handoffs. The cold
session fixture used a new runtime directory each time. The experimental
gateway requires [explicit opt-in](order-gateway.md#experimental-two-worker-gateway).

| Gateway | Clients | Order gateway CPU | Matching process CPU | Public distributor CPU |
| --- | --- | --- | --- | --- |
| Single | 34 | 82.5% | 46.5% | 37.1% |
| Single | 64 | 90.5% | 53.5% | 43.5% |
| Sharded | 34 | 118.2% | 52.2% | 29.5% |
| Sharded | 64 | 140.3% | 46.4% | 29.5% |

CPU is measured in one separate run per row with 2,600 orders per client
and one subscriber. Each percentage is cumulative process CPU divided by
elapsed workload time, with 100% equal to one core. The matching process
includes its journal writer.

## Paced mixed orders in one partition

One configured partition owned ALPHA, BETA, GAMMA, and DELTA. Each client
cycled through a resting New, Replace, Cancel, and a market New that filled
one lot, switching symbols each cycle. The same partition launcher ran
both gateways with local journal writes, live snapshots, and one public
TCP subscriber. These trials used Python 3.13 for the launcher and feed
reader. PostgreSQL and REST were outside these trials.

Clients started on staggered absolute schedules and waited for each
reply before sending their next order. Reply p99 starts at actual
submission. Scheduled p99 starts at the intended send time and includes
client scheduling and backlog. Each row is the median of three four-second
trials. The gateway variants alternated order within each pair.

[![One order is scheduled at 0 ms, submitted at 1 ms, and answered at 2.5 ms. Send lag is 1 ms, reply latency is 1.5 ms, and schedule-to-reply is 2.5 ms.](diagrams/paced-order-timing.svg)](diagrams/paced-order-timing.svg)

These intervals add for one order. Their p99 values are calculated independently.

| Clients | Offered orders/s | Gateway | Completed orders/s | Reply p99 (ms) | Scheduled p99 (ms) | Send lag p99 (ms) | Gateway CPU |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 34 | 10,000 | Default | 9,999 | 0.31 | 0.98 | 0.80 | 41.7% |
| 34 | 10,000 | Sharded | 9,999 | 0.35 | 1.02 | 0.78 | 52.6% |
| 34 | 20,000 | Default | 19,998 | 1.05 | 1.26 | 0.40 | 70.6% |
| 34 | 20,000 | Sharded | 19,998 | 0.61 | 0.85 | 0.37 | 94.2% |
| 64 | 10,000 | Default | 9,998 | 1.52 | 1.98 | 1.46 | 45.0% |
| 64 | 10,000 | Sharded | 9,998 | 0.48 | 1.77 | 1.44 | 62.3% |
| 64 | 20,000 | Default | 19,996 | 2.89 | 5.62 | 2.67 | 74.1% |
| 64 | 20,000 | Sharded | 19,998 | 2.79 | 3.95 | 0.94 | 110.9% |

Both gateways sustained the offered rates at the median. Compared with
the default, sharding used 26–50% more gateway CPU. At 34 clients and
20,000 orders/s, it reduced reply p99 by 42% and scheduled p99 by 33%.
At 64 clients and the same rate, the reductions were 4% and 30%.
The 64-client, 20,000 orders/s trials had variable scheduled tails.
Their trial p99 ranged from 5.52 to 26.52 ms on the default gateway and
3.86 to 65.81 ms on the sharded gateway. These are achieved rates under
the stated pacing.

CPU is total order gateway CPU across its threads divided by elapsed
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
| Limit match | 42 | 84 | 6.99 M |
| Cancel | 42 | 42 | 9.46 M |
| Modify | 83 | 84 | 6.23 M |
| Market match | 42 | 84 | 6.92 M |
| Resting add + cancel pair | 43 | 59 | — |
| 16-fill market sweep | 542 | 709 | — |

Add + cancel uses batches of 256 against 8,192 resting orders. The 16-fill
sweep times the taker with book setup outside the timed interval. Over
eight matched pairs, the add + cancel p99 moved from 56.6 to 59.2 ns with
overlapping trial ranges. The 16-fill sweep p99 moved from 729 to 709 ns.

Warming 24 books took **0.43 ms p50**. First resting order
p99 was **1.67 µs** with warmed books and **140 µs**
with lazy allocation. The reserved index showed zero growth events
over 65,535 inserts.

A `sim4` synthetic session processed **10,000,000 events across 8
instruments in 5.52 s** (1.81 million events/s), with **1.12 µs** event p99.
The session wrote the dated closing prices and updated `ltp_latest.csv`.

### Matching engine battle test

The matching engine was checked against a scan-based reference book. Each
trial built 65,536 live orders across 16 books, swept both sides with up to
4,096 fills per command, then ran 500,000 mixed limit, market, cancel, and
replace commands across all 24 symbols. The checks covered price-time
priority, fills, order responses, top of book, and last traded prices.
The reserve held through the deep-order burst.

#### 4,096-fill sweep profile and rerun

The initial run recorded one sweep at 645 µs. On a repeating fixture
with 4,096 resting orders per symbol, macOS `sample` attributed 81% of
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
separate ten-million-operation microbenchmarks above improved in median
throughput for all four workloads.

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
rings had an echo RTT of **167 ns p50** and **209 ns p99** (trial p99 range
167–375 ns). With 256 round trips in flight, the median was **18.7 million
round trips/s**. Each of the three trials verified 100,000 samples per
mode. The echo uses polling and carries no matching or socket I/O.

The TCP-only gateway test ends at the consumer's read of the order SHM ring.
The persistent and burst workloads mix New, Cancel, and Replace. The
fresh-connection probe includes TCP connection, authentication, and first
order delivery. Private replies and matching are outside these timings.

| TCP ingress workload | Client → SHM p99 (µs) | Gateway stamp → SHM p99 (µs) | Orders/s | Trials |
| --- | --- | --- | --- | --- |
| One persistent connection | 66.9 | 6.96 | 18,474 | 3 |
| 24-client burst | 501.5 | 1.04 | 1,059,722 | 3 |
| New connection, login, first order | 296.2 | 1.08 | 3,509 | 1 |

## Journaling, PostgreSQL, and recovery

The pipeline comparison used two runs per workload and mode, each with
2,000 orders per sender and one subscriber per partition. Fill-to-REST p99
includes polling and pagination. The REST observer polls every 20 ms after
a short page.

| Partitions × clients each | History mode | Reply p99 (µs) | Orders/s | Fill → REST p99 (ms) |
| --- | --- | --- | --- | --- |
| 1 × 1 | History off | 190.8 | 9,908 | — |
| 1 × 1 | Journal only | 152.9 | 9,753 | — |
| 1 × 1 | PostgreSQL | 252.3 | 8,921 | 92.0 |
| 2 × 4 | History off | 482.6 | 22,006 | — |
| 2 × 4 | Journal only | 475.6 | 22,304 | — |
| 2 × 4 | PostgreSQL | 605.1 | 21,158 | 70.0 |

The recovery rows are one fresh run per workload. Each stops PostgreSQL for
about three seconds and the ingester for about 1.5 seconds during trading.
Catch-up is measured from the last private reply until the last fill is
observed through REST. The one-partition run used 6,500 orders per client
to keep trading active across both faults. A shorter preliminary run
finished before the ingester fault and is retained with the raw logs.

| Setup | Verified fills | Orders/s | Reply p99 (ms) | Fill → REST p99 (s) | Catch-up (s) | Replay (s) |
| --- | --- | --- | --- | --- | --- | --- |
| 1 partition, 34 clients | 221,000 | 24,728 | 2.44 | 5.88 | 3.68 | 2.83 |
| 3 partitions, 100 clients | 220,000 | 22,556 | 5.04 | 5.83 | 3.71 | 2.79 |

Both runs verified exact replay from zero across all nine PostgreSQL tables.

## REST request performance

After the three-partition recovery and replay, a single FastAPI server
queried the settled PostgreSQL history from that run. Each cell comes from
320 requests per endpoint and concurrency level over persistent HTTP
connections. Request latency covers the complete HTTP response body.
Throughput is aggregate across the listed clients. This workload isolates
steady reads from active journal ingestion.

| REST workload | 1 client p99 (ms) | 1 client req/s | 8 clients p99 (ms) | 8 clients req/s |
| --- | --- | --- | --- | --- |
| partition routing | 2.81 | 407 | 8.09 | 1,355 |
| contracts | 6.36 | 243 | 14.63 | 760 |
| account | 8.64 | 180 | 23.47 | 546 |
| trade page 1000 | 10.22 | 140 | 37.52 | 295 |
| quote page 1000 | 9.85 | 127 | 46.82 | 233 |
| order history page 1000 | 36.98 | 29 | 438.53 | 32 |
| execution history page 1000 | 27.40 | 43 | 245.56 | 54 |

The native service snapshot reader, including file open and mapping,
measured **14.9 µs p50** and **21.6 µs p99** over 2,000 reads of a closed
partition for one participant.

## Coverage and remaining measurements

| Area | Coverage in this snapshot |
|---|---|
| Engine and session lifecycle | In-process matching, the 24-symbol engine battle test, sweeps, warmup, LTP rollover, and the eight-symbol `sim4` workload. |
| Live order paths | SHM round trip, TCP ingress and fresh login, configured single-loop and opt-in sharded gateways, plus paced mixed orders and private replies across four symbols. |
| Public market data | End-to-end trade and quote timing with one and four subscribers. Gap handling and snapshot recovery were checked for correctness. |
| History and API | History-off, journal-only, and PostgreSQL modes, replay and outage catch-up, representative REST routes, and native snapshot reads. |
| Still to measure | Dedicated hosts and real network conditions, public gap-to-snapshot duration, and REST request latency during active ingestion. The older simulator variants have no current timing here. |

The native engine, order gateway, SHM, matching gateway, sharded gateway,
public market-data, and configured PostgreSQL/REST integration checks
passed. Gateway session limits and file-descriptor recovery are correctness
checks. A denial-of-service capacity claim would require its own workload.

## Reproduce and refresh

```sh
make partition-services order-transport-sharded benchmark benchmarks/depth \
  benchmarks/warmup benchmarks/gateway_latency benchmarks/full_partition sims/sim4
make run-benchmark run-gateway-benchmark
make partition-services order-transport-sharded benchmarks/paced_mixed
python3 -B benchmarks/paced_mixed.py bin --clients 34 64 --rates 10000 20000 --seconds 4 --trials 3
data/rest-venv/bin/python -B benchmarks/history_pipeline.py bin \
  --workloads 1x1 2x4 --orders 2000 --trials 2 --poll-ms 20
data/rest-venv/bin/python -B benchmarks/history_battle.py bin
```

Raw outputs and the supplemental SHM, configured-node, one-partition
recovery, and REST probes are in the ignored
`data/benchmarks/current-performance-20261213/` directory. When refreshing
this page, keep the workload and timing boundary alongside each number.
Individual paced trials are in `data/benchmarks/paced-mixed-20261213/trials.jsonl`.
Keep before/after experiments in the [benchmark history](optimizations.md).
