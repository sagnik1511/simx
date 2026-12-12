# Performance and benchmarking

[Project overview](index.md) · [Engine guide](matchingEngine.md) · [Architecture](architecture.md)

Commands in this guide run from the project root. Each measurement describes the workload and revision that produced it. The runs below used an Apple M2 with macOS 26.7.3, Apple Clang 21, and C++17 `-O2`. Engine benchmarks measure in-process matching. The gateway benchmark measures TCP-to-SHM delivery on loopback.

## Single-subscriber public feed wake-up

The December 12, 2026 investigation compared the pre-optimization service,
the polling-and-batching version, and the public wake-up candidate with one
sender and one subscriber. Each diagnostic run took four-second macOS
stack samples and timestamped every 32nd trade across a 65,000-order
workload. The diagnostic timestamps use the local epoch clock. These
stage p99s describe separate distributions.

| Public path p99 (µs) | Before polling change | Polling and batching | Wake-up |
|---|---:|---:|---:|
| Engine timestamp → subscriber | 124 | 140 | 99 |
| Engine timestamp → distributor SHM read | 61 | 78 | 47 |
| Distributor SHM read → TCP send start | 2 | 2 | 9 |
| TCP send start → subscriber | 83 | 88 | 68 |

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

| Senders | Subscribers | Private order → reply p99 (µs) | Order → public trade p99 (µs) | Order → public quote p99 (µs) | Orders/s |
|---:|---:|---:|---:|---:|---:|
| 1 | 1 | 181.6 → 185.1 (+1.9%) | 213.6 → 167.7 (-21.5%) | 214.2 → 167.7 (-21.7%) | 9,780 → 9,498 (-2.9%) |
| 8 | 1 | 448.5 → 474.2 (+5.7%) | 474.9 → 481.5 (+1.4%) | 475.0 → 481.5 (+1.4%) | 23,651 → 22,350 (-5.5%) |
| 24 | 1 | 1,219.2 → 1,220.0 (+0.1%) | 1,198.6 → 1,212.5 (+1.2%) | 1,198.7 → 1,212.6 (+1.2%) | 24,048 → 22,869 (-4.9%) |
| 24 | 4 | 2,068.8 → 2,076.4 (+0.4%) | 2,129.5 → 2,137.0 (+0.3%) | 2,129.6 → 2,137.0 (+0.3%) | 13,206 → 13,383 (+1.3%) |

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

| Senders | Subscribers | Private order → reply p99 (µs) | Order → public trade p99 (µs) | Order → public quote p99 (µs) | Orders/s |
|---:|---:|---:|---:|---:|---:|
| 1 | 1 | 173.5 → 172.2 (-0.7%) | 192.4 → 213.9 (+11.2%) | 192.4 → 213.9 (+11.2%) | 9,185 → 9,891 (+7.7%) |
| 8 | 1 | 470.8 → 443.8 (-5.7%) | 484.0 → 470.8 (-2.7%) | 484.0 → 471.0 (-2.7%) | 23,190 → 23,193 (flat) |
| 24 | 1 | 1,220.9 → 1,187.1 (-2.8%) | 1,211.1 → 1,205.3 (-0.5%) | 1,211.1 → 1,205.4 (-0.5%) | 23,350 → 23,350 (flat) |
| 24 | 4 | 2,391.0 → 2,240.7 (-6.3%) | 2,438.6 → 2,269.8 (-6.9%) | 2,438.7 → 2,269.8 (-6.9%) | 11,550 → 13,029 (+12.8%) |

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

| Workload | p50 before → current (ns) | p99 before → current (ns) | p99.9 before → current (ns) |
|---|---:|---:|---:|
| Limit match | 42.0 → 42.0 | 84.0 → 84.0 | 125.0 → 146.0 |
| Cancel | 42.0 → 42.0 | 62.5 → 42.0 | 84.0 → 84.0 |
| Replace | 83.0 → 83.0 | 84.0 → 84.0 | 166.5 → 146.0 |
| Market match | 42.0 → 42.0 | 84.0 → 84.0 | 125.0 → 125.0 |
| Resting add+cancel | 46.7 → 47.4 | 57.0 → 54.5 | 100.6 → 98.4 |
| 16-fill market sweep | 583.0 → 583.0 | 645.5 → 708.0 | 792.0 → 833.5 |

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
| Resting add/cancel, 8,192 live orders | 47.04 → 46.63 ns | 66.89 → 65.11 ns |
| 16-fill market sweep | 583 → 542 ns | 792 → 750 ns |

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
| One warm connection, one order outstanding | 20,000 | 56.56 → 56.71 µs | 69.10 → 69.65 µs | 97.81 → 97.60 µs | 17,835 → 17,901 |
| 24 warm connections, bounded bursts | 98,304 | 49.23 → 51.40 µs | 509.60 → 508.71 µs | 528.29 → 530.85 µs | 1,006,008 → 1,002,700 |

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
| One warm connection, one order outstanding | 20,000 | 56.37 → 56.42 µs | 70.44 → 69.00 µs | 104.98 → 95.00 µs | 17,889 → 18,020 |
| 24 warm connections, bounded bursts | 98,304 | 49.02 → 49.06 µs | 506.35 → 508.15 µs | 528.12 → 536.54 µs | 1,013,285 → 1,004,841 |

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
| One warm connection, one order outstanding | 20,000 | 55.94 → 56.27 µs | 71.15 → 71.58 µs | 98.58 → 97.90 µs | 17,862 → 17,787 |
| 24 warm connections, bounded bursts | 98,304 | 48.60 → 48.52 µs | 510.00 → 509.79 µs | 531.08 → 524.36 µs | 1,022,546 → 1,017,580 |
| Fresh TCP connection to its first order | 1,200 | 178.52 → 201.79 µs | 209.38 → 233.71 µs | 282.79 → 293.17 µs | 5,185 → 4,628 |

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

## Pooled order-book and index nodes

The engine uses a session-owned unsynchronized pool for price levels, resting
FIFO entries, active-price tree entries, and live-order index nodes. Retiring
an order returns its nodes to the pool for reuse. The pool can retain acquired
chunks until teardown. Large allocations such as hash bucket arrays still go
to the upstream allocator. Orders remain caller-owned.

### Matched local measurements

On December 12, 2026, six alternating trials compared the pooled engine with
`6fba7a1` at two million iterations per standard workload.

| Workload | p50 before → after | p99 before → after | p99.9 before → after |
|---|---:|---:|---:|
| Limit match | 84 → 42 ns | 125 → 84 ns | 167 → 84 ns |
| Cancel | 83 → 42 ns | 84 → 42 ns | 125 → 84 ns |
| Replace | 125 → 83 ns | 167 → 84 ns | 229 → 125 ns |
| Market match | 83 → 42 ns | 125 → 84 ns | 167 → 84 ns |
| Resting add/cancel with 8,192 live orders | 77 → 47 ns | 80 → 50 ns | 139 → 89 ns |
| Market sweep across 16 price levels | 1,208 → 583 ns | 1,292 → 625 ns | 1,708 → 771 ns |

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
| Heap frees per 16-fill sweep | 64 | 0 |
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

| Workload | p50 before → after | p99 before → after | p99.9 before → after |
|---|---:|---:|---:|
| Limit match | 125 → 84 ns | 188 → 125 ns | 250 → 167 ns |
| Cancel | 83 → 83 ns | 84 → 84 ns | 125 → 125 ns |
| Replace | 166 → 125 ns | 167 → 167 ns | 250 → 230 ns |
| Market match | 125 → 83 ns | 146 → 125 ns | 188 → 146 ns |
| Resting add/cancel with 8,192 live orders | 105 → 77 ns | 149 → 96 ns | 186 → 138 ns |
| Market sweep across 16 price levels | 1,542 → 1,208 ns | 1,729 → 1,583 ns | 2,208 → 1,834 ns |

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
| Heap allocations during execution | 21 | 0 |
| Frees during execution | 68 | 64 |
| Frees in caller result cleanup | 17 | 0 |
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
| First resting order p50 | 15.4 µs | 125 ns |
| First resting order p95 | 119 µs | 584 ns |
| Index growth events per run | 15 | 0 |
| Worst observed insert across the three runs | 169 µs | 37.9 µs |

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
| Limit match | 229 ns | 146 ns | 230 ns |
| Cancel | 125 ns | 125 ns | 188 ns |
| Replace | 250 ns | 208 ns | 292 ns |
| Market match | 188 ns | 167 ns | 271 ns |
| Resting add/cancel with 8,192 live orders | 217 ns | 164 ns | 182 ns |
| Market sweep across 16 price levels | 2,000 ns | 2,042 ns | 2,271 ns |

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
- Use a separate profiling pass for attribution. Report an unmeasured change as such and include any noisy or worsened metric so it can be checked in the next matched run.

## Next measurements

1. Measure pooled order-index and price-level storage on the sweep and resting add/cancel paths. Track allocations per order, retained memory, and p99.9.
2. Decide what order and trade timestamps represent, then re-profile cancel and sweep when testing a different timestamp strategy.
3. Add a paced multi-instrument workload before setting an exchange latency target. Once the vendor gateway exists, report end-to-end latency separately from engine-call latency.
