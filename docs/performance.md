# Performance and benchmarking

[Project overview](index.md) · [Engine guide](matchingEngine.md) · [Architecture](architecture.md)

Commands in this guide run from the project root. Each measurement describes the workload and revision that produced it. The runs below used an Apple M2 with macOS 26.7.3, Apple Clang 21, and C++17 `-O2`. Engine benchmarks measure in-process matching. The gateway benchmark measures TCP-to-SHM delivery on loopback.

| Change color | Meaning |
|---|---|
| <span class="perf-result perf-gain">Green</span> | Improvement of at least 5% |
| <span class="perf-result perf-slight-gain">Pale green</span> | Smaller improvement or overlapping measured ranges |
| <span class="perf-result perf-loss">Red</span> | Regression of at least 5% |
| <span class="perf-result perf-slight-loss">Orange</span> | Smaller regression or overlapping measured ranges |

Arrows show the direction of the measured change. Percentages are relative to
the baseline, using unrounded trial data where available. Lower latency and
allocation counts are improvements, as is higher throughput. Unchanged values,
single-configuration measurements, and profile sample shares are uncolored.

## Idle PostgreSQL journal scans

Compared with `9aeaf69` on December 12, 2026, on the same Apple M2 with
Python 3.12.9 and PostgreSQL 16.9. Each trial warmed one connection against
64 closed session journals and timed 100 scans with no new records. Five
before/after pairs alternated checkout order against the same disposable
database. The old scanner queried for the advisory lock and durable
checkpoint for each archive on every scan. The new scanner checks the
file extent and only queries changed or unconfirmed journals. Active
batches also skip a session upsert unless they initialize or update the
session lifecycle.

| Metric | Before | After |
|---|---:|---:|
| Idle scan, median of trial means | 6.834 ms | <span class="perf-result perf-gain">0.463 ms <small>↓ 93.2%</small></span> |
| Idle scan, trial range | 6.778–6.924 ms | 0.461–0.465 ms |

The end-to-end workload used two partitions with distinct symbols, four
senders and one public subscriber per partition, and 2,000 orders per
sender. Five pairs used the same native binaries and fresh databases
per run. All 16,000 fills per run reached REST. The latencies below are
medians of trial p99s. The baseline and candidate ranges overlap for all
three metrics, so the end-to-end changes are inconclusive.

| Metric | Before | After |
|---|---:|---:|
| Order → private reply p99 | 630.5 µs | <span class="perf-result perf-slight-loss">643.5 µs <small>↑ 2.1%</small></span> |
| Order throughput | 20,528/s | <span class="perf-result perf-slight-loss">20,427/s <small>↓ 0.5%</small></span> |
| Fill → REST p99 | 102.9 ms | <span class="perf-result perf-slight-gain">99.5 ms <small>↓ 3.4%</small></span> |

The append, incomplete-header, partial-record, clean-close, and replay
checks verified that a consumed extent does not hide subsequent records.
To reproduce the idle scan, provide a checkout at `9aeaf69` and put the
PostgreSQL utilities on `PATH`.

```sh
make partition-services
data/rest-venv/bin/python benchmarks/history_scan.py /path/to/baseline-checkout
```

For the full pipeline workload, run the PostgreSQL case of
`benchmarks/history_pipeline.py bin --workloads 2x4 --orders 2000 --trials 5 --poll-ms 20`
in both checkouts with the same binaries.

### Runtime-isolated checkpoints

Compared the history ingester immediately before and after the runtime
schema change on December 12, 2026, on the same Apple M2 and PostgreSQL
16.9 setup. Repeated both workloads above with the same native binaries
and five alternating before/after pairs. The idle scan reused the same
64 archives. The live workload used two partitions, eight senders total,
one feed subscriber per partition and 16,000 validated fills per run.

| Metric | Before | After | Before trial range | After trial range |
|---|---:|---:|---:|---:|
| Idle scan, median of trial means | 0.458 ms | <span class="perf-result perf-slight-gain">0.457 ms <small>↓ 0.4%</small></span> | 0.454–0.470 ms | 0.454–0.459 ms |
| Order → private reply p99 | 791.7 µs | <span class="perf-result perf-slight-gain">643.5 µs <small>↓ 18.7%</small></span> | 581.0–840.0 µs | 596.1–754.7 µs |
| Order throughput | 20,570/s | <span class="perf-result perf-slight-gain">20,737/s <small>↑ 0.8%</small></span> | 20,313–20,729/s | 20,447–20,993/s |
| Fill → REST p99 | 122.7 ms | <span class="perf-result perf-slight-gain">92.8 ms <small>↓ 24.4%</small></span> | 96.7–143.1 ms | 77.7–117.1 ms |

All trial ranges overlap. The rerun shows no clear performance change.
The integration test verified independent opening prices, fills, totals
and positions for runtimes sharing a trading date and partition ID.
Replaying from a rewound checkpoint left the original totals unchanged.

## PostgreSQL history pipeline

Measured on December 12, 2026 on an Apple M2 running macOS 26.7.3, Apple
Clang 21 at C++17 `-O2`, Python 3.12.9, and PostgreSQL 16.9. The starting
point was the working tree based on `3471ab7`, with the PostgreSQL history
changes and the benchmark switch described below.

Each partition owned one instrument and ran its own TCP order gateway,
matching worker, public distributor, and public subscriber. Each sender
submitted 4,000 market orders with one outstanding at a time. An
order crossed one resting ask, produced one fill, and changed the best
ask quantity. Login, resting liquidity setup, warmup, database startup, and
final REST catch-up were outside the throughput timing. The driver validated
every private reply, public trade, quote, and sequence during each run.

The same matching binary, snapshot accounting, and public feed ran in all
three modes. Changes in the table use **History off** as the baseline for
each workload. **History off** used `--no-journal` on the configured worker.
**Journal only** wrote the native journal with no ingester. **PostgreSQL**
ran journal writers, the ingester, PostgreSQL, FastAPI, and the REST clients
on the same host. The PostgreSQL runs each started with empty databases.

| Partitions | Senders | History mode | Order → reply p99 (µs) | Orders/s | Fill → REST p50 (ms) | Fill → REST p99 (ms) |
|---:|---:|---|---:|---:|---:|---:|
| 1 | 1 | Off | 176.1 | 9,594 | — | — |
| 1 | 1 | Journal only | <span class="perf-result perf-slight-loss">186.6 <small>↑ 5.9%</small></span> | <span class="perf-result perf-slight-loss">9,593 <small>↓ &lt;0.1%</small></span> | — | — |
| 1 | 1 | PostgreSQL + REST | <span class="perf-result perf-loss">232.0 <small>↑ 31.7%</small></span> | <span class="perf-result perf-slight-loss">9,057 <small>↓ 5.6%</small></span> | 26.6 | 63.4 |
| 2 | 8 | Off | 480.5 | 21,762 | — | — |
| 2 | 8 | Journal only | <span class="perf-result perf-slight-loss">482.2 <small>↑ 0.4%</small></span> | <span class="perf-result perf-slight-gain"><strong>21,821</strong> <small>↑ 0.3%</small></span> | — | — |
| 2 | 8 | PostgreSQL + REST | <span class="perf-result perf-loss">617.6 <small>↑ 28.5%</small></span> | <span class="perf-result perf-loss">20,583 <small>↓ 5.4%</small></span> | 768.4 | 1,121.8 |

At one sender, the full pipeline raised reply p99 by 31.7% and reduced order
throughput by 5.6%. At eight senders, it raised reply p99 by 28.5% and reduced
throughput by 5.4%. The journal-only eight-sender results were within 0.4% of
history off on both metrics. With PostgreSQL enabled, the eight-sender reply
p99 ranged from 567 to 1,489 µs across trials, and REST p99 ranged from 978
to 1,247 ms. All 216,000 measured fills in the PostgreSQL trials were returned
by REST. The full-pipeline numbers combine PostgreSQL, ingestion, and
REST request handling on one host.

Order-to-reply p99 pools the TCP reply timings across partitions within
each trial. Throughput divides the measured order count by the span from
the first driver start through the last private and public drain. The table
reports the median of the six trial values in each mode and workload. Test
order rotated across modes and workloads to reduce run-order bias.

Fill-to-REST starts at the C++ trade's epoch timestamp and ends when the
first complete HTTP response containing that trade reaches the observer.
One observer per partition polled `GET /v1/history/trades` using the
journal cursor. It waited 20 ms after a short page and immediately fetched
another page when the prior page contained 1,000 rows. The reported delay
includes journal publication, database ingestion and commit, HTTP delivery,
and polling. REST visibility is unavailable in the two modes without
ingestion. The PostgreSQL runs validated every measured fill through REST.

Run from the repository root with the REST dependencies installed and
`initdb`, `pg_ctl`, and `createdb` on `PATH`. The runner creates and removes
its own local PostgreSQL clusters. The 36 trial rows are saved locally in
`data/benchmarks/history-pipeline-20261212.csv`.

```sh
make -j4 partition-services benchmarks/full_partition
data/rest-venv/bin/python -B benchmarks/history_pipeline.py bin \
  --workloads 1x1 2x4 --orders 4000 --trials 6 --poll-ms 20
```

### 100-client recovery results

On December 12, 2026, the battle workload put 100 authenticated clients on
three partitions on the same Apple M2 and PostgreSQL 16.9 setup. ALPHA,
BETA, and GAMMA handled 34, 33, and 33 clients. Each client submitted 2,200
orders with one outstanding at a time. The test stopped PostgreSQL for
about three seconds during trading, restarted it, then killed and restarted
the ingester after a separate 1.5-second interruption. One REST observer
per partition paginated the trade endpoint and validated all fills. Catch-up
time is measured from the last private reply to receipt of the last fill
through REST.

Each row is the median of two uninstrumented trials. Percent changes
use the baseline from that comparison. The runtime-isolation row uses
the earlier gateway and REST candidate as its reference.

| Comparison | Stack | Orders/s | Reply p99 (ms) | Fill → REST p50 (s) | Fill → REST p99 (s) | Catch-up after reply (s) |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Bulk ingestion comparison | Per-row ingester | **22,782** | 5.87 | 10.62 | 14.78 | 14.82 |
| Bulk ingestion comparison | Bulk ingester | <span class="perf-result perf-loss">21,585 <small>↓ 5.3%</small></span> | <span class="perf-result perf-gain"><strong>5.23</strong> <small>↓ 11.0%</small></span> | <span class="perf-result perf-gain"><strong>6.02</strong> <small>↓ 43.3%</small></span> | <span class="perf-result perf-gain"><strong>6.43</strong> <small>↓ 56.5%</small></span> | <span class="perf-result perf-gain"><strong>6.37</strong> <small>↓ 57.0%</small></span> |
| Gateway and REST comparison | Current bulk stack | **22,175** | 5.38 | — | 7.40 | 7.39 |
| Gateway and REST comparison | Gateway and REST changes | <span class="perf-result perf-slight-loss">21,844 <small>↓ 1.5%</small></span> | <span class="perf-result perf-slight-gain"><strong>5.28</strong> <small>↓ 1.8%</small></span> | — | <span class="perf-result perf-gain"><strong>6.60</strong> <small>↓ 10.8%</small></span> | <span class="perf-result perf-gain"><strong>6.56</strong> <small>↓ 11.3%</small></span> |
| Runtime isolation rerun | Runtime-isolated stack | <span class="perf-result perf-slight-loss">21,819 orders/s <small>↓ 0.1%</small></span> | <span class="perf-result perf-loss">5.76 ms <small>↑ 9.0%</small></span> | — | <span class="perf-result perf-loss">8.10 s <small>↑ 22.6%</small></span> | <span class="perf-result perf-loss">8.08 s <small>↑ 23.3%</small></span> |

Run the current fault workload from the repository root with the REST
dependencies installed and `initdb`, `pg_ctl`, and `createdb` on `PATH`.

```sh
make run-history-battle PYTHON=data/rest-venv/bin/python BENCHMARK_ARGS='--trials 2'
```

### Recovery profile and bulk history ingestion

In the instrumented baseline, the ingester spent 12.11 s across back-office
transactions, including 8.18 s in per-row execution inserts and result
retrieval. Market-data transactions took 5.74 s and journal decoding took
0.47 s. These are sums across batches. The median PostgreSQL query time was
0.44 ms for REST's reference lookup and 0.54 ms for its market-data lookup.
The final nonempty REST market-data query completed about 4 ms after the
last trade batch committed. The backlog was waiting for ingestion.

The ingester now uses `COPY` into connection-local staging tables. Set-based
SQL merges each batch and updates positions and traded totals from the newly
inserted rows in the same database transaction. The checkpoint still advances
after the back-office and market-data commits. The instrumented bulk run
spent 6.51 s in back-office transactions and 3.99 s in market-data
transactions. The C++ binaries were identical across runs, and the
uninstrumented runs used identical REST code.

Each row is the median of two uninstrumented runs. Catch-up fell by
57.0% and reply p99 fell by 11.0%. Aggregate throughput was
5.3% lower across these runs. The two baseline runs delivered
21,724 and 23,841 orders/s, and the two bulk runs delivered 21,562 and
21,608 orders/s. All 220,000 private replies, public trades and quotes,
and REST fills were verified per run. Replay and account reconciliation
passed after both restarts. REST returned HTTP 503 during the database
outage.

This version retained the 2,048-record limit per journal scan. An
8,192-record trial caught up in 5.52 s, with a 5.30 ms private reply p99
and 6.66 s fill-to-REST p99. The first 2,048-record bulk trial caught up in
6.53 s, with a 5.17 ms reply p99 and 6.58 s fill-to-REST p99.

Raw trial results and per-stage profiles are in the ignored
`data/benchmarks/rest-recovery-20261212/` directory.

### Reply throughput follow-up

The previous 5.3% difference came from two runs per mode on one host.
A new instrumented pair of the same 100-client, three-partition fault
workload delivered 22,462 orders/s with the per-row ingester and 22,706
orders/s with the bulk ingester. During the PostgreSQL outage the two
runs delivered 21,587 and 21,663 replies/s, respectively. Two further
uninstrumented bulk controls spanned 21,490 to 22,861 orders/s. The
original drop did not reproduce consistently enough to attribute it to
the switch to bulk writes.

Gateway counters recorded 48,540 empty polls across 113,734 poll turns
through the first 25,000 submissions per partition. These 42.7%
of turns had no ready descriptors and no buffered client work but still
scanned clients. The gateway now returns to the top of its loop on those
turns, where it checks deadlines and drains private SHM results. The history
trade and quote endpoints now use typed FastAPI responses. Encoding a
1,000-row trade page took 1.12 ms per call versus 10.20 ms with generic
encoding, averaged over 100 calls on that host. A page containing an
unsigned 64-bit maximum quantity decoded to identical JSON values.

Each row is the median of two uninstrumented runs. Both variants used the
same bulk ingester, PostgreSQL and ingester restarts, and per-symbol REST
polling. Every run validated 220,000 private replies, public trades and
quotes, and REST fills, with exact history replay and private account
reconciliation. The changes reduced both p99s and catch-up time. Aggregate
throughput remained within the control range and the median was 1.5%
lower. The test did not establish a throughput recovery.

Incremental deadline tracking, bounded SHM spinning with cached routing,
yielding after repeated empty polls, and lower process priority were
also tested. None showed a clear throughput gain, and lowering PostgreSQL,
REST and ingester priority extended catch-up to 9.77 s. Raw results and
process CPU samples are in the ignored
`data/benchmarks/reply-throughput-20261212/` directory.

### 100-client battle test with runtime isolation

The two runtime-isolated trials used normal process priority and reached
21,582–22,055 orders/s. Reply p99 ranged from 5.45 to 6.08 ms, fill-to-REST
p99 from 8.07 to 8.13 s, and catch-up from 8.05 to 8.12 s.

The comparison uses the earlier uninstrumented trials above, so it
does not isolate the effect of schema selection. Each rerun validated
220,000 private replies, public trades, public quotes, and REST fills.
The API returned HTTP 503 during the PostgreSQL outage and resumed
per-symbol trade pagination after recovery. Catch-up starts at the last
private reply and ends when the last fill is observed through REST.

After all three workers closed, the test stopped the ingester, rewound
all three checkpoints to zero, and replayed the committed journals in
5.12–5.40 seconds. Ordered row hashes matched before
and after replay across nine tables, including checkpoints, trades,
quotes, executions, positions, and traded totals. PostgreSQL held 220,100
trades including warmup fills and 440,200 private executions. The separate
integration test also verified two runtime directories sharing a database,
date, and partition ID without mixing their history.

The `benchmarks/history_battle.py` runner uses the shared
partition benchmark driver. Logs and trial JSON for these historical runs
are in the ignored `data/benchmarks/runtime-isolated-battle-20261212/` directory.

### Matched 100-client catch-up profile

The historical 6.56 s and 8.08 s medians came from different runs. A
diagnostic control changed only the schema from the runtime-specific
schema to `public` and caught up in 6.54–9.88 s.
Contemporaneous, unmodified runtime-schema runs spanned
6.91–7.40 s. The overlapping ranges leave
the historical difference unattributed to schema selection. One public-schema attempt
reported a public feed gap and was excluded.

In one instrumented baseline, the last trade batch committed **10.97 s**
after the last private reply. The REST observer received the last fill
**28 ms** later. After the ingester restart, back-office transactions took
7.47 s in total and market-data transactions took 4.47 s. These timings
include COPY, merge and commit work. COPY accounted for 3.17 s
across both databases. Journal reads
and decoding took 0.14 s and 0.45 s, respectively. The backlog was waiting
mainly for ingestion transactions and merges.

In the separate updated profile, the recovered ingester committed 120
trade-bearing batches versus 280 in the baseline profile. Its COPY work
took 1.95 s, back-office transactions 4.71 s, and market-data transactions
2.86 s. The final fill reached REST 40 ms after the last trade commit.

Staging rows now carry event fields only. Each merge supplies its common
trading date and partition ID once, instead of serializing, transmitting
and parsing them with every row. Journals still being written use 2,048
records per batch. After 100 ms without a write, batches can grow to
8,192 records while draining the backlog.

Two alternating baseline/updated pairs used the same native binaries,
100 clients split across ALPHA, BETA and GAMMA, 2,200 measured orders per
client, and the same PostgreSQL and ingester outages. The baseline used
runtime schemas and fixed 2,048-record batches. Table entries are medians
of trial results, with ranges shown to make the variation visible.

| Metric | Before | After | Before range | After range |
|---|---:|---:|---:|---:|
| Order throughput | 22,924 | <span class="perf-result perf-slight-loss">22,164 <small>↓ 3.3%</small></span> | 22,545–23,304 | 21,461–22,866 |
| Private reply p99 (ms) | 7.62 | <span class="perf-result perf-gain">5.53 <small>↓ 27.5%</small></span> | 7.09–8.16 | 5.26–5.80 |
| Fill → REST p99 (s) | 7.72 | <span class="perf-result perf-gain">6.44 <small>↓ 16.5%</small></span> | 7.71–7.73 | 6.11–6.78 |
| Catch-up after final reply (s) | 7.65 | <span class="perf-result perf-gain">5.65 <small>↓ 26.2%</small></span> | 7.64–7.65 | 5.16–6.13 |
| Replay from zero (s) | 5.49 | <span class="perf-result perf-gain">4.11 <small>↓ 25.1%</small></span> | 5.14–5.84 | 4.00–4.22 |

Every measured run validated all 220,000 private replies and REST fills,
and verified the associated public trades and quotes. Rewinding all three
checkpoints to zero reproduced the same nine PostgreSQL table digests.
The matching engine, TCP gateways, and journal writer used identical
native binaries. Reply p99 fell in both pairs. Aggregate throughput fell
3.3% at the median, with overlapping trial ranges. The throughput median
during the PostgreSQL outage, when neither version could ingest, was
22,371 replies/s before and 21,698 replies/s after. The trial variation leaves
the effect on throughput unresolved.

Eager batches of up to 8,192 records reduced catch-up from a 7.16 s
median to 5.03 s but lowered throughput by 4.3%. Enabling larger batches
only after the journal had gone quiet shortened replay, while catch-up
varied from 6.30 to 7.52 s across three trials. Smaller staging rows
with fixed-size batches caught up in 5.73 s and 8.15 s. The corresponding
baselines caught up in 6.47 s and 7.91 s.

The ignored `data/benchmarks/rest-catchup-matched-20261212/` directory
contains the trial JSON, profile timings, and test logs.

## Single-subscriber public feed wake-up

The December 12, 2026 investigation compared the pre-optimization service,
the polling-and-batching version, and the public wake-up candidate with one
sender and one subscriber. Each diagnostic run took four-second macOS
stack samples and timestamped every 32nd trade across a 65,000-order
workload. The diagnostic timestamps use the local epoch clock. These
stage p99s describe separate distributions. Both variants use the
pre-polling values as their comparison baseline.

| Public path p99 (µs) | Before polling change | Polling and batching | Wake-up |
|---|---:|---:|---:|
| Engine timestamp → subscriber | 124 | <span class="perf-result perf-loss">140 <small>↑ 12.9%</small></span> | <span class="perf-result perf-gain"><strong>99</strong> <small>↓ 20.2%</small></span> |
| Engine timestamp → distributor SHM read | 61 | <span class="perf-result perf-loss">78 <small>↑ 27.9%</small></span> | <span class="perf-result perf-gain"><strong>47</strong> <small>↓ 23.0%</small></span> |
| Distributor SHM read → TCP send start | 2 | 2 | <span class="perf-result perf-loss">9 <small>↑ 350.0%</small></span> |
| TCP send start → subscriber | 83 | <span class="perf-result perf-loss">88 <small>↑ 6.0%</small></span> | <span class="perf-result perf-gain"><strong>68</strong> <small>↓ 18.1%</small></span> |

With the polling-and-batching version, most of the added tail was present
before the distributor read the event from SHM. Encoding and preparation for
the TCP send stayed at about 2 µs at p99 in the diagnostic runs. In the
single-subscriber profile the distributor frequently sampled in `poll` and
`sched_yield`. A trial that published the trade and quote in a single SHM
write produced about the same number of TCP batches and left the tail
higher in its diagnostic run.

The single-subscriber distributor now arms a wake-up when its SHM ring is
empty, checks for new work, and waits on the existing Unix control socket.
The matching worker sends a nonblocking byte only for an armed reader. The
idle wait has a 1 ms fallback. Multiple subscribers still use the previous
polling and batching policy. The private reply is enqueued before sending a
public wake-up. The public SHM ABI was bumped for the arming flag. Yielding
accounted for 610 of 3,586 distributor stacks before the change and fell
below the five-sample reporting threshold afterward. The updated profile
includes the blocking `poll` that waits for the notification.

### Same-workload rerun

Three alternating baseline/updated pairs used 8,000 orders per sender, one
outstanding order per sender, and one fill plus one public quote per order.
Each pair used the same Apple M2 loopback setup as the preceding runs.
All p99 columns use medians of trial percentiles. The four-subscriber
public measurements pool the four receivers within each trial.

| Comparison | Senders | Subscribers | Private reply p99 (µs) | Public trade p99 (µs) | Public quote p99 (µs) | Orders/s |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Control polling and batching | 1 | 1 | 173.5 → <span class="perf-result perf-slight-gain"><strong>172.2</strong> <small>↓ 0.7%</small></span> | **192.4** → <span class="perf-result perf-loss">213.9 <small>↑ 11.2%</small></span> | **192.4** → <span class="perf-result perf-loss">213.9 <small>↑ 11.2%</small></span> | 9,185 → <span class="perf-result perf-gain"><strong>9,891</strong> <small>↑ 7.7%</small></span> |
| Single-subscriber wake-up | 1 | 1 | **181.6** → <span class="perf-result perf-slight-loss">185.1 <small>↑ 1.9%</small></span> | 213.6 → <span class="perf-result perf-gain"><strong>167.7</strong> <small>↓ 21.5%</small></span> | 214.2 → <span class="perf-result perf-gain"><strong>167.7</strong> <small>↓ 21.7%</small></span> | **9,780** → <span class="perf-result perf-slight-loss">9,498 <small>↓ 2.9%</small></span> |
| Control polling and batching | 8 | 1 | 470.8 → <span class="perf-result perf-gain"><strong>443.8</strong> <small>↓ 5.7%</small></span> | 484.0 → <span class="perf-result perf-slight-gain"><strong>470.8</strong> <small>↓ 2.7%</small></span> | 484.0 → <span class="perf-result perf-slight-gain"><strong>471.0</strong> <small>↓ 2.7%</small></span> | 23,190 → 23,193 (flat) |
| Single-subscriber wake-up | 8 | 1 | **448.5** → <span class="perf-result perf-loss">474.2 <small>↑ 5.7%</small></span> | **474.9** → <span class="perf-result perf-slight-loss">481.5 <small>↑ 1.4%</small></span> | **475.0** → <span class="perf-result perf-slight-loss">481.5 <small>↑ 1.4%</small></span> | **23,651** → <span class="perf-result perf-loss">22,350 <small>↓ 5.5%</small></span> |
| Control polling and batching | 24 | 1 | 1,220.9 → <span class="perf-result perf-slight-gain"><strong>1,187.1</strong> <small>↓ 2.8%</small></span> | 1,211.1 → <span class="perf-result perf-slight-gain"><strong>1,205.3</strong> <small>↓ 0.5%</small></span> | 1,211.1 → <span class="perf-result perf-slight-gain"><strong>1,205.4</strong> <small>↓ 0.5%</small></span> | 23,350 → 23,350 (flat) |
| Single-subscriber wake-up | 24 | 1 | **1,219.2** → <span class="perf-result perf-slight-loss">1,220.0 <small>↑ 0.1%</small></span> | **1,198.6** → <span class="perf-result perf-slight-loss">1,212.5 <small>↑ 1.2%</small></span> | **1,198.7** → <span class="perf-result perf-slight-loss">1,212.6 <small>↑ 1.2%</small></span> | **24,048** → <span class="perf-result perf-slight-loss">22,869 <small>↓ 4.9%</small></span> |
| Control polling and batching | 24 | 4 | 2,391.0 → <span class="perf-result perf-gain"><strong>2,240.7</strong> <small>↓ 6.3%</small></span> | 2,438.6 → <span class="perf-result perf-gain"><strong>2,269.8</strong> <small>↓ 6.9%</small></span> | 2,438.7 → <span class="perf-result perf-gain"><strong>2,269.8</strong> <small>↓ 6.9%</small></span> | 11,550 → <span class="perf-result perf-gain"><strong>13,029</strong> <small>↑ 12.8%</small></span> |
| Single-subscriber wake-up | 24 | 4 | **2,068.8** → <span class="perf-result perf-slight-loss">2,076.4 <small>↑ 0.4%</small></span> | **2,129.5** → <span class="perf-result perf-slight-loss">2,137.0 <small>↑ 0.3%</small></span> | **2,129.6** → <span class="perf-result perf-slight-loss">2,137.0 <small>↑ 0.3%</small></span> | 13,206 → <span class="perf-result perf-slight-gain"><strong>13,383</strong> <small>↑ 1.3%</small></span> |

Each comparison used its own alternating baseline. The separate loopback
profile below also reports p50 and p99.9.

Run from the repository root.

```sh
make run-full-partition-benchmark BENCHMARK_ARGS='--trials 3'
python3 -B benchmarks/full_partition.py bin --clients 24 --subscribers 4 --orders 8000 --trials 3
python3 -B benchmarks/full_partition.py bin --clients 1 --orders 65000 --trials 1 --profile-seconds 4 --profile-dir /tmp/simx-single-public
```

## Control polling and public TCP batching

On December 12, 2026, the matching worker's two Unix control checks were
combined and scheduled on a 100 µs cadence during idle SHM polling. The
worker retains its idle yield cadence and checks for a disconnected response
peer on the same 100 µs cadence while the result ring is full. With multiple
subscribers, the public distributor checks TCP readiness on a 25 µs cadence
and combines live frames for a nominal 12 µs window or until its batch
reaches 3,264 bytes. Single-subscriber batches are sent immediately. A pending
live batch is flushed before a recovery or a new subscriber's snapshot.

The before and after builds used the same local single-partition workload
shown below. Each sender submitted 8,000 market orders, with one outstanding
at a time. Each fill produced a private result and a public trade and quote.
There were three alternating baseline/updated pairs per workload.
The p99 values are medians of trial p99s. Percent changes use unrounded
measurements. Lower p99 and higher throughput indicate improvement.

[Matched loopback results](#same-workload-rerun).

The first prototype also reduced the worker's yield frequency and throttled
public readiness checks for single subscribers. It raised throughput by 22%
with four subscribers, but the eight-sender single-subscriber trade p99
rose from 473 to 653 µs. The shipped version keeps the worker's earlier yield
cadence and checks the public socket every pass for a single subscriber.
The remaining tradeoff in these runs was the single-sender public p99, which
rose by 21.5 µs even as order throughput increased. At 24 senders and four
subscribers, public p99 improved in two of the three matched pairs.

A separate five-second profile sampled the updated 24-sender,
four-subscriber workload. Percentages describe sampled stacks and include
time spent in kernel calls. The prior four-subscriber profile below provides
the baseline stack mix.

| Process | Updated samples by top of stack |
|---|---|
| Matching worker | poll 25%, yield 65% |
| Public distributor | poll 47%, send 39%, yield 6%, clock 6% |
| Order gateway | poll 67%, send 20%, receive 11% |

### Standalone matching engine

Six alternating trials compared the current engine with `8b5ac75` using
two million iterations per standard workload and the same depth harness.
The polling and TCP changes live in the surrounding services. These runs
measure in-process matching and order lifecycle operations.

[Matched engine results](#matched-matching-engine-workloads).

Run from the repository root.

```sh
make run-full-partition-benchmark
python3 -B benchmarks/full_partition.py bin --clients 24 --subscribers 4 --orders 8000 --trials 3
python3 -B benchmarks/compare.py 8b5ac75 --trials 6 --iterations 2000000
```

## Full single-partition loopback benchmark

On December 12, 2026, the benchmark ran the TCP order gateway, matching
worker, and public TCP distributor as three processes on the same Apple M2
(4 performance and 4 efficiency cores). It used the local single-partition
working tree based on `8b5ac75`. Each logged-in sender ran in its own
thread with one outstanding market order. One preloaded ask supplied exactly
one fill per command. Each order generated one private reply, one public
trade, and one public quote. Authentication, the initial snapshot, and warmup
orders were outside the measured workload. A unique order quantity correlated
each trade and its following quote with the originating request. The harness
checked every reply, trade, quote, and public sequence.

Five trials per sender count used one public subscriber. Three additional
trials used 24 senders and four subscribers. Each sender submitted 8,000
measured orders per trial. Values below are medians of the trial-level
percentiles, in microseconds. The four-subscriber percentiles pool all four
receivers within each trial.

| Senders | Public subscribers | Orders/s | Order → reply p50 / p99 / p99.9 | Order → public trade p50 / p99 / p99.9 | Order → public quote p50 / p99 / p99.9 |
|---:|---:|---:|---:|---:|---:|
| 1 | 1 | 9,244 | 106.4 / 151.0 / 260.1 | 107.5 / 198.5 / 272.6 | 107.5 / 198.5 / 272.6 |
| 8 | 1 | 23,807 | 333.1 / 436.9 / 527.3 | 334.2 / 474.1 / 2,047.8 | 334.2 / 474.1 / 2,047.8 |
| 24 | 1 | 24,201 | 989.3 / 1,151.8 / 1,411.3 | 988.6 / 1,159.9 / 1,353.6 | 988.6 / 1,160.0 / 1,353.6 |
| 24 | 4 | 12,263 | 1,982.1 / 2,248.5 / 2,415.2 | 2,024.6 / 2,297.9 / 2,449.6 | 2,024.6 / 2,298.0 / 2,449.6 |

Order latency starts just before the client's submit call and ends when the
private reply is decoded or the public TCP read completes the corresponding
frame. For the downstream timing below, the start is the engine's result or
trade timestamp. The endpoints run on the same host and these downstream
samples use its epoch clock. Trade and quote often arrive in the same TCP
read. Throughput includes all measured commands and the time to drain their
public events.

| Senders | Public subscribers | Engine result → reply p50 / p99 (µs) | Engine trade → public read p50 / p99 (µs) |
|---:|---:|---:|---:|
| 1 | 1 | 53.0 / 73.0 | 53.0 / 118.0 |
| 8 | 1 | 157.0 / 229.0 | 157.0 / 271.0 |
| 24 | 1 | 483.0 / 589.0 | 481.0 / 606.0 |
| 24 | 4 | 981.0 / 1,135.0 | 1,023.0 / 1,198.0 |

With one subscriber, throughput rose to about 23.8k orders/s at eight senders
and reached about 24.2k at 24. Private p99 grew from about 437 µs to 1.15 ms
over the same step. Four co-located public subscribers reduced throughput to
about 12.3k orders/s. These figures include scheduling and TCP loopback
delivery for the clients and all three services. The eight-sender public
p99.9 varied from 0.52 to 8.33 ms across trials.

### Profile

Separate five-second macOS `sample` runs at 1 ms intervals profiled the
three service threads with 24 senders. These are sampled stacks, including
time in kernel calls.

| Process | One public subscriber | Four public subscribers |
|---|---|---|
| TCP order gateway | poll 44%, send 34%, recv 21% | poll 69%, send 19%, recv 11% |
| Matching worker | poll 89%, yield 9% | poll 90%, yield 9% |
| Public distributor | poll 57%, send 28%, yield 14% | poll 41%, send 49%, yield 9% |

Most matching-worker stacks were in control-socket polling or yielding
between SHM reads. Matching and wire encoding appeared in comparatively few
stacks. The results identify polling, socket delivery, and same-host
scheduling as the first areas to measure in finer detail. The profile does
not isolate network delivery from runnable-thread wake-up time or predict
latency on separate hosts.

Run the benchmark from the repository root. The runner starts fresh service
processes with temporary sockets, credentials, and LTP files for each trial.

```sh
make run-full-partition-benchmark
python3 -B benchmarks/full_partition.py bin --clients 24 --subscribers 4 --orders 8000 --trials 3
python3 -B benchmarks/full_partition.py bin --clients 24 --orders 18000 --trials 1 --profile-dir /tmp/simx-profile
python3 -B benchmarks/full_partition.py bin --clients 24 --subscribers 4 --orders 7000 --trials 1 --profile-dir /tmp/simx-profile-fanout
```

## Private results and public quotes

Six alternating local trials compared the existing engine with the public
feed's read-only best-price query using `benchmarks/depth.cpp`. Quote volume
is maintained in the matching worker when the public feed is enabled. The
benchmark times engine calls without TCP, SHM, or market publication.

| Engine workload | p50 before → after | p99 before → after |
|---|---:|---:|
| Resting add/cancel, 8,192 live orders | 47.04 → <span class="perf-result perf-slight-gain"><strong>46.63 ns</strong> <small>↓ 0.9%</small></span> | 66.89 → <span class="perf-result perf-slight-gain"><strong>65.11 ns</strong> <small>↓ 2.7%</small></span> |
| 16-fill market sweep | 583 → <span class="perf-result perf-slight-gain"><strong>542 ns</strong> <small>↓ 7.0%</small></span> | 792 → <span class="perf-result perf-slight-gain"><strong>750 ns</strong> <small>↓ 5.3%</small></span> |

The sweep shifts by about one local timer tick. Treat these measurements as a
regression check. An earlier prototype updated volume inside the engine and
raised the separate sweep median from 583 to 833 ns. The shipped engine exposes
best prices and the worker handles volume accounting. The end-to-end test
checks that private results continue when the public ring is full and that
the public sequence reports the gap.

## Mixed TCP orders and compact frame experiment

On December 12, 2026, two series of ten alternating pairs compared the
48-byte TCP protocol against a compact version selected during authentication.
The prototype used a one-byte type header, with lengths of 28 bytes for New,
19 for Cancel, and 35 for Replace. It took participant identity from the
authenticated session. The average order payload fell from 48 to 27.33 bytes
at an even action mix, a 43.1% reduction. Authentication used a 48-byte frame
in both builds.

The workload cycled New, Cancel, and Replace in equal proportions. Both
builds used pre-encoded messages, the same TCP write schedule, and the same
cross-process SHM reader. The burst case used 16 orders per write and up to
384 outstanding orders. Every received order was checked against its expected
payload and participant. Timing ran from the client TCP write to the SHM read
on IPv4 loopback. The benchmark exercised transport without a matching engine
or order acknowledgments.

The table reports medians of the ten trial-level statistics from the second
series, after reducing partial-frame bookkeeping in the prototype.

| Workload | Orders per trial | p50 fixed → compact | p99 fixed → compact | p99.9 fixed → compact | Orders/s fixed → compact |
|---|---:|---:|---:|---:|---:|
| One warm connection, one order outstanding | 20,000 | **56.56** → <span class="perf-result perf-slight-loss">56.71 µs <small>↑ 0.3%</small></span> | **69.10** → <span class="perf-result perf-slight-loss">69.65 µs <small>↑ 0.8%</small></span> | 97.81 → <span class="perf-result perf-slight-gain"><strong>97.60 µs</strong> <small>↓ 0.2%</small></span> | 17,835 → <span class="perf-result perf-slight-gain"><strong>17,901</strong> <small>↑ 0.4%</small></span> |
| 24 warm connections, bounded bursts | 98,304 | **49.23** → <span class="perf-result perf-slight-loss">51.40 µs <small>↑ 4.4%</small></span> | 509.60 → <span class="perf-result perf-slight-gain"><strong>508.71 µs</strong> <small>↓ 0.2%</small></span> | **528.29** → <span class="perf-result perf-slight-loss">530.85 µs <small>↑ 0.5%</small></span> | **1,006,008** → <span class="perf-result perf-slight-loss">1,002,700 <small>↓ 0.3%</small></span> |

The compact version's burst median was higher in all ten second-series pairs.
Burst throughput improved in five pairs. Median gateway CPU time across both
workloads was 0.3861 → 0.3866 seconds per run. The first series also showed
flat throughput and a higher burst median. The gateway retained the 48-byte
protocol based on these results. Both series measured small writes on local loopback.

The prototype passed tests for mixed frame lengths, fragmentation, coalescing,
authenticated identity, an unknown type, and expiration of a partial frame.
Run the 48-byte mixed baseline from the repository root.

```sh
make benchmarks/gateway_latency
./bin/benchmarks/gateway_latency --mixed
```

## TCP gateway frame decoding

On December 12, 2026, six interleaved trials per build compared the local
hardened snapshot with direct decoding from the socket buffer. The change
removes the intermediate order-frame copy and uses fixed-width endian reads.
The gateway skips compaction when the receive buffer is fully consumed and
advances through clients without a modulo operation per client. Version 1
uses 48-byte TCP records and 64-byte SHM commands.

| Workload | Commands per trial | TCP-to-SHM p50 before → after | p99 before → after | p99.9 before → after | Orders/s before → after |
|---|---:|---:|---:|---:|---:|
| One warm connection, one order outstanding | 20,000 | **56.37** → <span class="perf-result perf-slight-loss">56.42 µs <small>↑ &lt;0.1%</small></span> | 70.44 → <span class="perf-result perf-slight-gain"><strong>69.00 µs</strong> <small>↓ 2.0%</small></span> | 104.98 → <span class="perf-result perf-gain"><strong>95.00 µs</strong> <small>↓ 9.5%</small></span> | 17,889 → <span class="perf-result perf-slight-gain"><strong>18,020</strong> <small>↑ 0.7%</small></span> |
| 24 warm connections, bounded bursts | 98,304 | **49.02** → <span class="perf-result perf-slight-loss">49.06 µs <small>↑ &lt;0.1%</small></span> | **506.35** → <span class="perf-result perf-slight-loss">508.15 µs <small>↑ 0.4%</small></span> | **528.12** → <span class="perf-result perf-slight-loss">536.54 µs <small>↑ 1.6%</small></span> | **1,013,285** → <span class="perf-result perf-slight-loss">1,004,841 <small>↓ 0.8%</small></span> |

Values are medians of the trial-level statistics. The sender clocks each TCP
write and the receiver clocks the SHM read. Bursts use 16 records per write
with up to 384 commands in flight. Each write shares a start timestamp across
its records. Matching and acknowledgments are outside the timed path. From
the first complete-frame decode to the SHM read, the optimized build measured
0.17 µs median in both workloads and 8.48 µs and 2.69 µs at p99, respectively.
This interval includes the receiver's observation time and can vary with
scheduling. Gateway process CPU across the two workloads was 0.385 → 0.382 s
per run.

Two scratch variants explored the TCP path:

- Padding each frame to 64 bytes moved one-sender p99 from 69.00 to 69.77 µs
  and burst throughput from 1,004,841 to 992,248 orders/s. Burst p99 was
  507.75 µs. This probe varied the bytes per frame with the same batching and
  does not quantify the impact of reducing the frame below 48 bytes.
- Polling without blocking for up to 80 µs after processing an order moved
  one-sender p50 from 56.42 to 50.65 µs and p99 from 69.00 to 68.13 µs.
  Gateway CPU across the workloads rose from 0.382 to 0.554 s per run.
  The shipped gateway retains the blocking wait.

Run the measured warm workloads and the transport regressions with:

```sh
make run-gateway-benchmark
make run-gateway-test run-shm-test
```

The benchmark emits CSV to stdout and gateway process CPU time to stderr.
To send CSV to a file, build with `make benchmarks/gateway_latency` and run
`./bin/benchmarks/gateway_latency > gateway.csv`. Add `--fresh` to measure
1,200 connections from the start of TCP connect through the first SHM read.
The current client waits for the login ACK before its first order. The
historical fresh-connection results below used the earlier handshake.

## TCP gateway and session hardening

On December 12, 2026, six alternating pairs compared the hardened gateway
with the local gateway snapshot immediately before the idle and partial-frame
deadlines, descriptor backoff, and participant authentication. The harness used
a separate gateway process and drained SHM directly. These measurements cover
loopback delivery through the gateway. Matching and receiver logging were
outside the measured path.

| Workload | Commands per trial | TCP-to-SHM p50 before → after | p99 before → after | p99.9 before → after | Orders/s before → after |
|---|---:|---:|---:|---:|---:|
| One warm connection, one order outstanding | 20,000 | **55.94** → <span class="perf-result perf-slight-loss">56.27 µs <small>↑ 0.6%</small></span> | **71.15** → <span class="perf-result perf-slight-loss">71.58 µs <small>↑ 0.6%</small></span> | 98.58 → <span class="perf-result perf-slight-gain"><strong>97.90 µs</strong> <small>↓ 0.7%</small></span> | **17,862** → <span class="perf-result perf-slight-loss">17,787 <small>↓ 0.4%</small></span> |
| 24 warm connections, bounded bursts | 98,304 | 48.60 → <span class="perf-result perf-slight-gain"><strong>48.52 µs</strong> <small>↓ 0.2%</small></span> | 510.00 → <span class="perf-result perf-slight-gain"><strong>509.79 µs</strong> <small>↓ &lt;0.1%</small></span> | 531.08 → <span class="perf-result perf-slight-gain"><strong>524.36 µs</strong> <small>↓ 1.3%</small></span> | **1,022,546** → <span class="perf-result perf-slight-loss">1,017,580 <small>↓ 0.5%</small></span> |
| Fresh TCP connection to its first order | 1,200 | **178.52** → <span class="perf-result perf-loss">201.79 µs <small>↑ 13.0%</small></span> | **209.38** → <span class="perf-result perf-loss">233.71 µs <small>↑ 11.6%</small></span> | **282.79** → <span class="perf-result perf-slight-loss">293.17 µs <small>↑ 3.7%</small></span> | **5,185** → <span class="perf-result perf-loss">4,628 <small>↓ 10.7%</small></span> |

The timer starts at the sender's TCP write for warm connections and before
connect for fresh connections. Burst traffic uses 16 frames per write and at
most 384 in flight. The timestamp for each burst write is shared by its frames.
The hardened fresh-connection case includes authentication. Its median rose by
23.27 µs in this comparison. Established throughput differed by less than 1% in
both workloads.

Using the gateway's complete-frame receive timestamp as the start point, the
hardened gateway-to-SHM-read p99 was 1.67 µs on one warm connection and 2.25 µs in
the burst. These samples include the receiver's observation time. The tests
exercise normal local order traffic. Latency over a network and behavior during
descriptor exhaustion were outside these timings.

## Matched matching-engine workloads

These three in-process comparisons used two million iterations per standard
workload. Each row retains its own baseline and timing distribution. Results
are in nanoseconds. Cold-start warmup, allocation profiles, and the earlier
runs with different iteration counts remain in their own sections.

| Comparison | Workload | p50 before → after | p99 before → after | p99.9 before → after |
| --- | --- | ---: | ---: | ---: |
| Reusable trade results | Limit match | 125 → <span class="perf-result perf-gain"><strong>84 ns</strong> <small>↓ 32.8%</small></span> | 188 → <span class="perf-result perf-gain"><strong>125 ns</strong> <small>↓ 33.5%</small></span> | 250 → <span class="perf-result perf-gain"><strong>167 ns</strong> <small>↓ 33.2%</small></span> |
| Pooled book and index nodes | Limit match | 84 → <span class="perf-result perf-gain"><strong>42 ns</strong> <small>↓ 50.0%</small></span> | 125 → <span class="perf-result perf-gain"><strong>84 ns</strong> <small>↓ 32.8%</small></span> | 167 → <span class="perf-result perf-gain"><strong>84 ns</strong> <small>↓ 49.7%</small></span> |
| Later engine rerun | Limit match | 42.0 → 42.0 | 84.0 → 84.0 | **125.0** → <span class="perf-result perf-loss">146.0 <small>↑ 16.8%</small></span> |
| Reusable trade results | Cancel | 83 → 83 ns | 84 → 84 ns | 125 → 125 ns |
| Pooled book and index nodes | Cancel | 83 → <span class="perf-result perf-gain"><strong>42 ns</strong> <small>↓ 49.4%</small></span> | 84 → <span class="perf-result perf-gain"><strong>42 ns</strong> <small>↓ 50.0%</small></span> | 125 → <span class="perf-result perf-gain"><strong>84 ns</strong> <small>↓ 32.8%</small></span> |
| Later engine rerun | Cancel | 42.0 → 42.0 | 62.5 → <span class="perf-result perf-gain"><strong>42.0</strong> <small>↓ 32.8%</small></span> | 84.0 → 84.0 |
| Reusable trade results | Replace | 166 → <span class="perf-result perf-gain"><strong>125 ns</strong> <small>↓ 24.7%</small></span> | 167 → 167 ns | 250 → <span class="perf-result perf-gain"><strong>230 ns</strong> <small>↓ 8.0%</small></span> |
| Pooled book and index nodes | Replace | 125 → <span class="perf-result perf-gain"><strong>83 ns</strong> <small>↓ 33.6%</small></span> | 167 → <span class="perf-result perf-gain"><strong>84 ns</strong> <small>↓ 49.7%</small></span> | 229 → <span class="perf-result perf-gain"><strong>125 ns</strong> <small>↓ 45.4%</small></span> |
| Later engine rerun | Replace | 83.0 → 83.0 | 84.0 → 84.0 | 166.5 → <span class="perf-result perf-gain"><strong>146.0</strong> <small>↓ 12.3%</small></span> |
| Reusable trade results | Market match | 125 → <span class="perf-result perf-gain"><strong>83 ns</strong> <small>↓ 33.6%</small></span> | 146 → <span class="perf-result perf-gain"><strong>125 ns</strong> <small>↓ 14.4%</small></span> | 188 → <span class="perf-result perf-gain"><strong>146 ns</strong> <small>↓ 22.3%</small></span> |
| Pooled book and index nodes | Market match | 83 → <span class="perf-result perf-gain"><strong>42 ns</strong> <small>↓ 49.4%</small></span> | 125 → <span class="perf-result perf-gain"><strong>84 ns</strong> <small>↓ 32.8%</small></span> | 167 → <span class="perf-result perf-gain"><strong>84 ns</strong> <small>↓ 49.7%</small></span> |
| Later engine rerun | Market match | 42.0 → 42.0 | 84.0 → 84.0 | 125.0 → 125.0 |
| Reusable trade results | Resting add/cancel with 8,192 live orders | 105 → <span class="perf-result perf-gain"><strong>77 ns</strong> <small>↓ 26.7%</small></span> | 149 → <span class="perf-result perf-gain"><strong>96 ns</strong> <small>↓ 35.6%</small></span> | 186 → <span class="perf-result perf-gain"><strong>138 ns</strong> <small>↓ 25.8%</small></span> |
| Pooled book and index nodes | Resting add/cancel with 8,192 live orders | 77 → <span class="perf-result perf-gain"><strong>47 ns</strong> <small>↓ 39.0%</small></span> | 80 → <span class="perf-result perf-gain"><strong>50 ns</strong> <small>↓ 37.5%</small></span> | 139 → <span class="perf-result perf-gain"><strong>89 ns</strong> <small>↓ 36.0%</small></span> |
| Later engine rerun | Resting add+cancel | **46.7** → <span class="perf-result perf-slight-loss">47.4 <small>↑ 1.5%</small></span> | 57.0 → <span class="perf-result perf-slight-gain"><strong>54.5</strong> <small>↓ 4.4%</small></span> | 100.6 → <span class="perf-result perf-slight-gain"><strong>98.4</strong> <small>↓ 2.2%</small></span> |
| Reusable trade results | Market sweep across 16 price levels | 1,542 → <span class="perf-result perf-gain"><strong>1,208 ns</strong> <small>↓ 21.7%</small></span> | 1,729 → <span class="perf-result perf-gain"><strong>1,583 ns</strong> <small>↓ 8.4%</small></span> | 2,208 → <span class="perf-result perf-gain"><strong>1,834 ns</strong> <small>↓ 16.9%</small></span> |
| Pooled book and index nodes | Market sweep across 16 price levels | 1,208 → <span class="perf-result perf-gain"><strong>583 ns</strong> <small>↓ 51.7%</small></span> | 1,292 → <span class="perf-result perf-gain"><strong>625 ns</strong> <small>↓ 51.6%</small></span> | 1,708 → <span class="perf-result perf-gain"><strong>771 ns</strong> <small>↓ 54.9%</small></span> |
| Later engine rerun | 16-fill market sweep | 583.0 → 583.0 | **645.5** → <span class="perf-result perf-loss">708.0 <small>↑ 9.7%</small></span> | **792.0** → <span class="perf-result perf-loss">833.5 <small>↑ 5.2%</small></span> |

## Pooled order-book and index nodes

The engine uses a session-owned unsynchronized pool for price levels, resting
FIFO entries, active-price tree entries, and live-order index nodes. Retiring
an order returns its nodes to the pool for reuse. The pool can retain acquired
chunks until teardown. Large allocations such as hash bucket arrays still go
to the upstream allocator. Orders remain caller-owned.

### Matched local measurements

On December 12, 2026, six alternating trials compared the pooled engine with
`6fba7a1` at two million iterations per standard workload.

[Matched engine results](#matched-matching-engine-workloads).

The sweep p99 fell about 52%. The small single-call results are close to the
local timer's 42 ns granularity. The resting add/cancel figures are percentiles
of batch averages.

### Sweep profile

Six-second macOS `sample` runs at 1 ms intervals used the same
[sweep driver](https://github.com/sagnik1511/simx/blob/main/benchmarks/sweep_profile.cpp) for both builds. Sample shares
are taken within the taker call. A separate counter intercepted both ordinary
and aligned heap allocation for the first and second sweeps.

| Taker-path measure | Before | Pooled |
|---|---:|---:|
| Heap allocations per 16-fill sweep | 0 | 0 |
| Heap frees per 16-fill sweep | 64 | <span class="perf-result perf-gain"><strong>0</strong> <small>↓ 100.0%</small></span> |
| Sample share in heap allocation/deallocation | 51.4% | 0% observed |
| Sample share in pool bookkeeping | 0% | 10.7% |
| Sample share in wall-clock reads | 21.6% | 48.6% |
| Sample share in active-price tree work, excluding allocator | 8.8% | 25.0% |

Clock reads became the largest sampled cost. These shares describe each
build's own total sample count. Pool chunk growth and teardown happen
outside the measured taker call.

### Reproduction and verification

```sh
make run-test
python3 benchmarks/compare.py 6fba7a1 --trials 6 --iterations 2000000
make benchmarks/warmup
./bin/benchmarks/warmup
```

Use the [sweep profiling command](#reproducing-the-sweep-profile) below
for stack attribution. The 146 regression checks passed, including reuse
of a retired order ID across books. The teardown probe counted seven
allocations and seven frees. The index probe measured 15 bucket changes
without reservation and zero with reservation, using the actual bucket
count to distinguish rehashes from pool growth.

One matched pair of ten-million-event `sim4` runs agreed on eight session
counters and on the complete closing LTP CSV. macOS `time -l` reported
maximum RSS of 1,218 → 1,178 MiB and peak memory footprint of
1,295 → 1,431 MiB. These are whole-process measurements
from one run per build. They include simulator allocations and the storage
the engine retains for reuse.

## Reusable trade results

The engine appends fills by value to a caller-owned buffer. Each new or replace
command clears the previous results and keeps the buffer's capacity. Callers
reserve for the expected fills per order during warmup. An order that exceeds
the reservation can grow the buffer and still reports every fill.

### Matched local measurements

On December 12, 2026, six alternating trials compared the working tree with
`a59ba09` at two million iterations per standard workload. The comparison
harness builds the same workload against both APIs. Legacy trade destruction
runs outside individual order timing.

[Matched engine results](#matched-matching-engine-workloads).

The sweep median fell about 22%. Cancel latency was flat. Its benchmark loop
still got faster because it also includes resting-order setup. Resting add and
cancel use batch-average latency.

### Sweep profile

Six seconds of macOS `sample` at a 1 ms interval per build, using the same
[sweep driver](https://github.com/sagnik1511/simx/blob/main/benchmarks/sweep_profile.cpp). Sample shares refer to the taker
call stack. A separate allocation-counting probe timed the same 16-fill order
with capacity reserved for 16 results in the candidate.

| Taker-path measure | Before | Reusable storage |
|---|---:|---:|
| Heap allocations during execution | 21 | <span class="perf-result perf-gain"><strong>0</strong> <small>↓ 100.0%</small></span> |
| Frees during execution | 68 | <span class="perf-result perf-gain"><strong>64</strong> <small>↓ 5.9%</small></span> |
| Frees in caller result cleanup | 17 | <span class="perf-result perf-gain"><strong>0</strong> <small>↓ 100.0%</small></span> |
| Sample share in allocation/deallocation | 58.0% | 51.0% |
| Sample share in wall-clock reads | 18.9% | 21.4% |

The 64 remaining frees retire consumed book and index nodes and empty levels.
The sampled shares describe each run's own total. The higher clock share
reflects a larger proportion of the remaining work. Timestamp placement was
the same in both builds.

### Reproducing the sweep profile

```sh
make run-test
python3 benchmarks/compare.py a59ba09 --trials 6 --iterations 2000000
make CXXFLAGS='-std=c++17 -O2 -g -I. -Isimx/include -fno-omit-frame-pointer -fno-optimize-sibling-calls' benchmarks/sweep_profile
./bin/benchmarks/sweep_profile &
sweep_pid=$!
sample "$sweep_pid" 6 1 -mayDie -file /tmp/simx-sweep.sample.txt
wait "$sweep_pid"
```

All 143 engine checks passed, including result reuse after rejection,
execution order across levels, and a sweep that exceeds the reservation.
The main demo and all four simulator drivers built against the new API.

## Active-book warmup and live-order index reservation

SIMX allocates the selected order books and reserves the live-order index before processing orders. The engine owns books and price levels and releases them at teardown. `sim4` warms eight books and reserves index capacity for five million live orders across them. The index can grow beyond that capacity.

### Matched local measurements

On December 12, 2026, [the warmup benchmark](https://github.com/sagnik1511/simx/blob/main/benchmarks/warmup.cpp) ran with lazy and preallocated books in the same build. Three runs alternated order and measured 96 first resting orders per mode per run. A separate phase inserted 65,536 live orders per mode against a book already allocated in both modes. First-order percentiles are medians of the three runs.

| Metric | Lazy or unreserved | Warmed or reserved |
|---|---:|---:|
| First resting order p50 | 15.4 µs | <span class="perf-result perf-gain"><strong>125 ns</strong> <small>↓ 99.2%</small></span> |
| First resting order p95 | 119 µs | <span class="perf-result perf-gain"><strong>584 ns</strong> <small>↓ 99.5%</small></span> |
| Index growth events per run | 15 | <span class="perf-result perf-gain"><strong>0</strong> <small>↓ 100.0%</small></span> |
| Worst observed insert across the three runs | 169 µs | <span class="perf-result perf-gain"><strong>37.9 µs</strong> <small>↓ 77.6%</small></span> |

The median warmup for all 24 books was about 0.31 ms. The insert maximum includes sources of delay beyond index growth.

A separate steady-state comparison against `c1dd6e6` used three alternating trials of one million iterations per standard workload. Resting add/cancel p99 rose from 139 ns to 154 ns, and 16-fill sweep p99 fell from 1.92 µs to 1.71 µs. Remeasure both workloads when changing book ownership, allocation, or index layout.

### Reproduction and verification

```sh
make run-test
make benchmarks/warmup
./bin/benchmarks/warmup
python3 benchmarks/compare.py c1dd6e6 --trials 3 --iterations 1000000
```

All 136 engine checks passed. The teardown probe counted 14 allocations and 14 frees while two caller-owned orders were still resting. A ten-million-event `sim4` run completed and published its closing LTP snapshot.

## Earlier matching-engine optimization and profiling

The pre-warmup engine moved trade vectors out of results, stopped reinserting an already-active price, and skipped the intermediate cancel report when replacing an order. The comparison on December 12, 2026 used six alternating trials against `34e73f6`, with two million iterations per standard workload.

| Workload | Baseline p99 | Pre-warmup engine p99 | Pre-warmup engine p99.9 |
|---|---:|---:|---:|
| Limit match | 229 ns | <span class="perf-result perf-gain"><strong>146 ns</strong> <small>↓ 36.2%</small></span> | 230 ns |
| Cancel | 125 ns | 125 ns | 188 ns |
| Replace | 250 ns | <span class="perf-result perf-gain"><strong>208 ns</strong> <small>↓ 16.8%</small></span> | 292 ns |
| Market match | 188 ns | <span class="perf-result perf-gain"><strong>167 ns</strong> <small>↓ 11.2%</small></span> | 271 ns |
| Resting add/cancel with 8,192 live orders | 217 ns | <span class="perf-result perf-gain"><strong>164 ns</strong> <small>↓ 24.4%</small></span> | 182 ns |
| Market sweep across 16 price levels | **2,000 ns** | <span class="perf-result perf-slight-loss">2,042 ns <small>↑ 2.1%</small></span> | 2,271 ns |

Single-fill limit matching and resting add/cancel improved at p99. The sweep was roughly flat at p99. Cancel p99.9 rose from 167 ns to 188 ns and market-match p99.9 rose from 250 ns to 271 ns.

### Profile attribution

Separate six-second macOS `sample` runs, with a 1 ms interval, produced these shares of samples within each operation's call stacks.

| Operation | Allocation and deallocation | Wall-clock reads |
|---|---:|---:|
| Resting add to a warm book | 51% | 32% |
| Cancel at a level that stays active | 35% | 51% |
| 16-fill sweep | 56% | 20% |

An allocation-counting probe recorded three allocations for a resting add at an existing level and 21 allocations and 68 frees inside a 16-fill sweep. The sweep profile isolates matching from book setup and caller cleanup. These measurements are from the pre-warmup engine.

### Reproducing the comparison

Use the pre-warmup source at `c1dd6e6` as the candidate to reproduce that scope. All 132 engine checks passed for that revision.

```sh
python3 benchmarks/compare.py 34e73f6 --trials 6 --iterations 2000000
```

The [comparison harness](https://github.com/sagnik1511/simx/blob/main/benchmarks/compare.py) builds the same benchmark sources against both versions and alternates run order. Standard latency figures time individual engine calls. Loop runtime includes setup and cleanup. Resting add/cancel percentiles use averages over batches of 256 pairs, and the 16-fill sweep times one taker order.

## Recording future changes

- Add an entry by optimization. Describe the implementation, exact before and after revisions, workload and timing boundaries, paired results, tradeoffs, and correctness checks.
- Hold the machine, compiler, flags, and workload constant across a comparison. Record p50, p99, and p99.9 where the sample size supports them. Keep raw runs under the ignored `data/` directory.
- Add baseline-relative percentage badges to comparable results. Use the softer
  colors for overlapping ranges, and leave profile composition uncolored.
- Use a separate profiling pass for attribution. Report an unmeasured change as such and include any noisy or worsened metric so it can be checked in the next matched run.

## Next measurements

1. Measure pooled order-index and price-level storage on the sweep and resting add/cancel paths. Track allocations per order, retained memory, and p99.9.
2. Decide what order and trade timestamps represent, then re-profile cancel and sweep when testing a different timestamp strategy.
3. Add a paced multi-instrument workload before setting an exchange latency target. Once the vendor gateway exists, report end-to-end latency separately from engine-call latency.
