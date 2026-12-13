# Optimizations and benchmark history

[Project overview](index.md) · [Current performance](performance.md) · [Engine guide](matchingEngine.md) · [Architecture](architecture.md)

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

## Private fill delivery

Trade execution now produces one private fill for each side before the
matching worker queues the command result. Fill messages carry the unsigned
raw execution price and use a 52-byte TCP frame or the 64-byte tagged SHM
private event record. The order gateway batches queued private bytes by
connection. Trade publication to the public feed still runs before the
private ring drain.

On December 13, 2026, two alternating before/after pairs used the same
working-tree baseline based on `ed8d112`, Apple M2 and loopback, Apple
Clang 21 with C++17 `-O2`, and PostgreSQL 16.9. Each pair used 34 ALPHA,
33 BETA, and 33 GAMMA senders, raw tick steps 5, 2, and 10, and 2,200
measured orders per client. The candidate drives both sides of private
delivery and checks the exact raw price. The PostgreSQL and ingester
interruptions, history observers, book setup, and measurement boundaries
were identical. The REST contract rename was verified separately. Each run verified 220,000 measured private results, public
trades and quotes, and REST fills, then checked exact replay across nine
PostgreSQL tables.

| Metric | Before median | After median | Before range | After range |
| --- | ---: | ---: | ---: | ---: |
| Throughput (orders/s) | 9,247 | <span class="perf-result perf-loss">7,956 <small>↓ 14.0%</small></span> | 9,165–9,328 | 7,950–7,962 |
| Reply p99 (ms) | 20.75 | <span class="perf-result perf-slight-loss">21.84 <small>↑ 5.2%</small></span> | 18.23–23.28 | 20.63–23.05 |
| Fill → REST p99 (s) | 7.81 | <span class="perf-result perf-slight-gain">7.77 <small>↓ 0.5%</small></span> | 7.56–8.05 | 7.48–8.05 |
| REST catch-up after last reply (s) | 4.83 | <span class="perf-result perf-gain">3.31 <small>↓ 31.3%</small></span> | 3.99–5.67 | 2.97–3.66 |
| Replay (s) | 5.20 | <span class="perf-result perf-slight-gain">5.18 <small>↓ 0.4%</small></span> | 4.82–5.58 | 4.66–5.70 |

Catch-up starts at the last private result. Candidate trading ran at a
different rate, so the outage and ingestion loads differed over time.
The catch-up figures include that change in load.

The private sweep benchmark used the same two TCP clients and matching
worker with one lot at each successive raw price. The clock starts just
before sending the market order and stops after reading its complete
private stream through the result. The candidate also drains and verifies
every maker fill on the other TCP connection. Book setup and taker frame
validation are outside the measured interval. Public distribution and
history are outside this fixture. Each build ran three trials with 128
shallow sweeps and eight deep sweeps per trial. Deep sweeps report maxima
per trial given the sample count. A deep candidate sweep delivers 8,192
private fill frames across the two connections before the next command.

| Metric | Before median | After median | Before range | After range |
| --- | ---: | ---: | ---: | ---: |
| 16-fill sweep p50 (µs) | 137.5 | <span class="perf-result perf-slight-loss">143.2 <small>↑ 4.2%</small></span> | 135.0–158.3 | 142.0–143.9 |
| 16-fill sweep p99 (µs) | 275.8 | <span class="perf-result perf-slight-gain">207.9 <small>↓ 24.6%</small></span> | 172.3–366.8 | 183.2–217.0 |
| 4,096-fill sweep p50 (µs) | 504.8 | <span class="perf-result perf-loss">13,063.8 <small>↑ 2488.0%</small></span> | 433.3–576.8 | 12,247.9–13,231.4 |
| 4,096-fill sweep trial maximum (µs) | 797.3 | <span class="perf-result perf-loss">13,372.7 <small>↑ 1577.2%</small></span> | 474.2–890.6 | 13,054.6–13,783.6 |

Run the matching and gateway build for each version. Use the same driver
for both binaries, passing `--with-fills` for the candidate.

```sh
make partition-services benchmarks/full_partition
python3 -B benchmarks/private_sweep.py bin --with-fills
```

The raw results and configured 100-client runner are in
`data/benchmarks/private-fills-20261213/`. The archived first baseline
run was a smoke check and is outside the paired summary.

## Batching private fill delivery

The initial 4,096-fill result was dominated by delivery. The matcher
built the fills in about 0.30 ms. The order gateway sent 426,038 bytes in
257 TCP sends, which took about 7.09 ms in the instrumented run. The
gateway drained at most 64 records before returning to socket polling.
While it drained those batches, the matcher waited for space in the
1,024-slot SHM ring. No send returned `EAGAIN` during those sweeps.
The matcher and gateway intervals overlap.

On a sweep with at least 64 private events, the matching worker now
publishes the available prefix with one SHM cursor update. The gateway
takes up to 256 records in one drain when at least 64 are ready. It
continues to route and flush individual replies when the ring holds a
shorter queue. Both sides keep their raw prices, FIFO order and session
routing, and the command result follows its fills.

### Delivery profile

Median across six instrumented deep sweeps per build. The two sockets
received all 8,192 private fills and the taker's result on every sweep.

| Instrumented 4,096-fill sweep | Before | After |
| --- | ---: | ---: |
| Matching worker execution (ms) | 0.30 | 0.31 |
| Post-execution through private SHM publication (ms) | 8.37 | 2.19 |
| Full-ring retries | 20,315 | 4,761 |
| TCP send calls | 257 | 65 |
| TCP send wall time (ms) | 7.09 | 1.73 |
| Gateway socket polls | 150 | 54 |

In the instrumented 100-client baseline, the gateway made a median of
**1.49 TCP sends per order result** over reporting windows of
at least 8,192 results per partition. Filling clients and passive
counterparties use separate sockets. The additional socket work helps
explain the original throughput drop when per-side fills were enabled.

### Matched sweep results

Three alternating pairs ran on the same Apple M2 with Apple Clang 21,
C++17 `-O2`, and loopback TCP. Each trial timed 128 sweeps at 16 fills and
eight at 4,096 fills. Both builds delivered raw private fills to both
sides. The timer starts at taker submission and stops when its private
stream is read through the final result. Validation and book setup are
outside that interval.

| Metric | Before median | After median | Before range | After range |
| --- | ---: | ---: | ---: | ---: |
| 16-fill sweep p50 (µs) | 147.0 | <span class="perf-result perf-slight-gain">145.5 <small>↓ 1.0%</small></span> | 146.7–163.7 | 144.4–149.0 |
| 16-fill sweep p99 (µs) | 200.1 | <span class="perf-result perf-slight-gain">195.8 <small>↓ 2.2%</small></span> | 170.8–276.4 | 194.2–251.6 |
| 4,096-fill sweep p50 (µs) | 13,852.1 | <span class="perf-result perf-gain">5,661.5 <small>↓ 59.1%</small></span> | 13,753.2–15,939.5 | 5,602.2–5,900.8 |
| 4,096-fill sweep trial max (µs) | 24,875.4 | <span class="perf-result perf-gain">6,047.3 <small>↓ 75.7%</small></span> | 18,237.2–36,805.2 | 5,965.1–6,621.0 |

### Matched 100-client results

Two alternating pairs used the same default gateway, 34 ALPHA clients,
33 BETA clients, and 33 GAMMA clients with raw steps 5, 2, and 10.
The workload ran 2,200 measured orders per client with the original
PostgreSQL and ingester outages. Every run verified 220,000 private
results, both sides of the private fills, public trades and quotes,
REST fill visibility, and exact replay across nine PostgreSQL tables.

| Metric | Before median | After median | Before range | After range |
| --- | ---: | ---: | ---: | ---: |
| Throughput (orders/s) | 7,748 | <span class="perf-result perf-slight-loss">7,515 <small>↓ 3.0%</small></span> | 7,597–7,898 | 7,295–7,735 |
| Order-to-result p99 (ms) | 27.49 | <span class="perf-result perf-slight-loss">32.91 <small>↑ 19.7%</small></span> | 17.97–37.01 | 32.37–33.46 |
| Fill → REST p99 (s) | 8.01 | <span class="perf-result perf-slight-gain">7.89 <small>↓ 1.5%</small></span> | 7.08–8.94 | 5.93–9.85 |
| REST catch-up after last result (s) | 3.05 | <span class="perf-result perf-slight-gain">2.99 <small>↓ 2.0%</small></span> | 0.11–5.98 | 1.75–4.22 |
| Replay (s) | 4.94 | <span class="perf-result perf-slight-gain">4.79 <small>↓ 3.1%</small></span> | 4.77–5.12 | 4.70–4.88 |

The earlier throughput loss remains open after these 100-client runs.
Reply p99 rose at the median, with overlapping trial ranges. The large
sweep gain held across all three pairs.

Applying batch reads at every queue depth reduced the deep sweep p50
from 12.78 to 5.60 ms. Throughput in its two 100-client runs was 7,294
and 7,711 orders/s against 7,488 and 9,406 orders/s for the baseline.
A second experiment added a passive-fill coalescing window. It reached
8,597 and 7,890 orders/s, with reply p99 of 22.28 and 60.46 ms, against
matched baselines of 8,243 and 7,725 orders/s and reply p99 near 19.5 ms.
The retained implementation gates batching on burst size and keeps the
immediate flush policy.

Use `make partition-services benchmarks/full_partition` for each
checkout and `python3 -B benchmarks/private_sweep.py bin --with-fills`
for the sweep. Raw trials, the configured 100-client runner, and
diagnostic instrumentation are in
`data/benchmarks/private-fill-batching-20261213/`.

## Command wake-ups for idle matching workers

The 100-client fault workload runs the exchange, load drivers, PostgreSQL,
ingestion, and REST on the same host. In a separate baseline sample, 2,027
of 3,973 matching-thread stacks were in the kernel yield path and 1,712
were in control-socket polling. The order gateway had about 73% of
its sampled stacks in `poll`. Stack samples include blocked time.

The single-loop gateway and matching worker now use the existing Unix
control socket to signal a queued command when the worker is idle. The
worker arms the notification and rechecks SHM before waiting. An active
worker continues to drain commands directly from the ring. Direct SHM
producers and the sharded gateway retain their polling behavior. The
command ring is ABI version 5. TCP and private fill records retain their
formats, including the unsigned raw execution price.

In the separate profiling runs, median matching-worker CPU snapshots
were **30.1% before** and **5.4% after**, where 100%
represents one core for one process. Kernel yield stacks in the sampled
matching process went from 2,027 to 0. The
profiling runs are separate from the matched timing results. Gateway
samples remained concentrated in socket calls. Its collapsed top-of-stack
counts were 2,989 polls, 748 sends and 334 receives before, and 1,906 polls,
1,477 sends and 663 receives after. This includes the added command wake
sends.

### Matched 100-client results

Two alternating pairs ran on one Apple M2 with loopback TCP, Apple Clang
21 with C++17 `-O2`, and PostgreSQL 16.9. Each run used 34 ALPHA, 33 BETA,
and 33 GAMMA clients, raw tick steps 5, 2, and 10, and 2,200 measured
orders per client. Both builds delivered raw private fills and verified
220,000 private results, both sides of every measured fill, all public
trades and quotes, REST visibility, and exact replay across nine
PostgreSQL tables. Both used the same database and ingester outages.

| Metric | Before median | After median | Before range | After range |
| --- | ---: | ---: | ---: | ---: |
| Throughput (orders/s) | 7,620 | <span class="perf-result perf-slight-gain">7,658 <small>↑ 0.5%</small></span> | 7,610–7,630 | 7,622–7,695 |
| Order-to-result p99 (ms) | 35.86 | <span class="perf-result perf-slight-gain">25.11 <small>↓ 30.0%</small></span> | 21.20–50.52 | 17.85–32.36 |
| Fill to REST p99 (s) | 10.85 | <span class="perf-result perf-slight-gain">6.81 <small>↓ 37.2%</small></span> | 7.13–14.57 | 6.30–7.33 |
| Catch-up after last result (s) | 4.98 | <span class="perf-result perf-slight-gain">2.34 <small>↓ 53.1%</small></span> | 2.21–7.75 | 0.07–4.61 |
| Replay (s) | 4.90 | <span class="perf-result perf-slight-loss">5.02 <small>↑ 2.5%</small></span> | 4.79–5.01 | 4.68–5.37 |

### Matched private sweeps

Three alternating pairs used the same two TCP clients and standalone
matching worker. Each trial included 128 sweeps at 16 fills and eight at
4,096 fills. Both builds delivered every fill with the raw price and
quantity to both sides through the existing burst batching path.

| Metric | Before median | After median | Before range | After range |
| --- | ---: | ---: | ---: | ---: |
| 16-fill p50 (µs) | 145.46 | <span class="perf-result perf-slight-gain">145.33 <small>↓ 0.1%</small></span> | 144.92–149.83 | 143.75–146.50 |
| 16-fill p99 (µs) | 172.17 | <span class="perf-result perf-slight-gain">171.25 <small>↓ 0.5%</small></span> | 161.08–371.12 | 162.25–203.50 |
| 4,096-fill p50 (ms) | 5.59 | <span class="perf-result perf-slight-loss">5.67 <small>↑ 1.3%</small></span> | 5.55–5.64 | 5.67–5.75 |
| 4,096-fill trial max (ms) | 5.91 | <span class="perf-result perf-slight-loss">5.93 <small>↑ 0.3%</small></span> | 5.83–5.94 | 5.91–6.17 |

Command wake-ups improved median reply p99 in these pairs. The ranges
overlap, and the faster median throughput was less than one percent above
the control. The earlier throughput loss remains open.

Reply-side notifications were tested separately. That variant measured
7,693 orders/s and 28.04 ms reply p99, against 7,821 orders/s and 17.81 ms
for its paired controls. One matched macOS persistent-readiness trial moved throughput from
7,806 to 7,841 orders/s and reply p99 from 18.24 to 54.74 ms. The
retained build uses the existing socket poller and command wake-ups.

Raw trials, build and integration logs, sample stacks, and the configured
100-client driver are in `data/benchmarks/order-wake-20261213/`.

## One versus two gateway workers with a slow fill reader

On December 13, 2026, two alternating pairs used the same Apple M2,
loopback TCP, Apple Clang 21 with C++17 `-O2`, and PostgreSQL 16.9.
The 100 trading clients were split 34/33/33 across ALPHA, BETA and GAMMA
with raw tick steps 5/2/10. Each client sent 2,200 market orders and kept
at most eight unanswered orders on its authenticated connection. Each
partition also had a passive maker and one public subscriber. The
single-loop gateway was compared with two socket workers and one
sequencer per partition, using the existing wake and routing policies. Both modes ran the same PostgreSQL and ingester
outages while trading.

The ALPHA maker paused its private TCP reads for 100 ms after every
1,024 measured fills, for 73 pauses. The other makers read continuously.
The order-to-result clock starts at submission and stops after the
taker has read its own fill and result. Aggregate throughput uses the
window from the first driver's start through the last driver's measured
trading and public-feed work. Maker delivery lag separately measures
time from the fill timestamp to its application read. Verifying receipt
of all maker fills is required for a successful trial.

| Metric | One worker median | Two workers median | One worker range | Two workers range |
| --- | ---: | ---: | ---: | ---: |
| Aggregate orders/s | 9,806 | <span class="perf-result perf-gain">12,102 <small>↑ 23.4%</small></span> | 9,506–10,106 | 11,657–12,547 |
| Order-to-result p50 (ms) | 76.62 | <span class="perf-result perf-slight-gain">63.96 <small>↓ 16.5%</small></span> | 65.26–87.99 | 61.66–66.27 |
| Order-to-result p99 (ms) | 118.71 | <span class="perf-result perf-gain">108.60 <small>↓ 8.5%</small></span> | 117.39–120.04 | 104.36–112.85 |
| Fill-to-REST p99 (s) | 7.29 | <span class="perf-result perf-slight-loss">7.44 <small>↑ 2.1%</small></span> | 7.27–7.31 | 7.31–7.57 |
| Catch-up after last result (s) | 0.87 | <span class="perf-result perf-loss">6.29 <small>↑ 621.1%</small></span> | 0.11–1.63 | 5.52–7.05 |

Two workers completed more orders and had lower reply p99 in both pairs.
The catch-up timer starts at the last order result. Results finished
sooner with two workers, while the fill-to-REST p99 was similar.

Per-partition metrics use the medians of the two successful trials for
each mode. The ALPHA latency row shows active clients sharing a gateway
with the slow maker.

| Partition | Trading clients | One worker orders/s | Two workers orders/s | One worker p50 / p99 (ms) | Two workers p50 / p99 (ms) |
| --- | ---: | ---: | ---: | ---: | ---: |
| ALPHA | 34 | 3,338 | 4,116 | 76.44 / 118.55 | 64.11 / 108.30 |
| BETA | 33 | 3,237 | 3,995 | 76.69 / 118.70 | 63.92 / 108.67 |
| GAMMA | 33 | 3,240 | 3,994 | 76.72 / 118.86 | 63.90 / 108.71 |

| Slow ALPHA maker | One worker median | Two workers median |
| --- | ---: | ---: |
| Fill delivery p50 (ms) | 52.33 | 42.22 |
| Fill delivery p99 (ms) | 151.51 | 143.29 |
| Trial maximum delivery lag (ms) | 162.99 | 157.18 |

Each successful trial verified all **220,000 measured orders**, both
sides of the private raw fills, public trades and quotes, REST visibility,
and exact replay across nine PostgreSQL tables. Excluded attempts with a public feed gap or invalid frame totaled 1 for one worker and 1 for two workers. The programmed pauses
create a slow application reader. This harness measures delivery lag
and has no counter for a full gateway reply ring.

Use the same executable build for both modes.

```sh
make partition-services order-transport-sharded benchmarks/full_partition
python3 -B benchmarks/history_battle.py bin --max-in-flight 8 --slow-reader
python3 -B benchmarks/history_battle.py bin --max-in-flight 8 --slow-reader --sharded-gateway
```

Raw output and the paired runner are in
`data/benchmarks/gateway-workers-slow-reader-20261213/`.

### Three socket workers

A follow-up pair on December 13, 2026 compared the same bounded raw-fill
workload with two and three socket workers per partition. It used the same
100 trading clients, eight-order window, slow ALPHA maker, and injected
PostgreSQL and ingester outages. Each partition kept one sequencer.
Both runs verified 220,000 measured orders, private and public fills,
and exact PostgreSQL replay. One attempt hit a public-feed gap and was retried.

| Metric | Two socket workers | Three socket workers |
| --- | ---: | ---: |
| Orders/s | 11,320 | 11,377 |
| Reply p50 (ms) | 68.67 | 67.11 |
| Reply p99 (ms) | 116.55 | 119.02 |
| Slow ALPHA maker fill p99 (ms) | 142.01 | 142.26 |

Select the three-worker gateway with `--gateway-workers 3`. The raw
comparison is in `data/benchmarks/three-gateway-workers-20261213/`.

## Compact price grids

The engine allocates one level slot per legal wire price. On a five-unit
grid the 0–100,000 range uses 20,001 slots per side, down from 100,001.
The active-price sets store slot indices, and trades and quotes still
report unsigned wire prices. The display multiplier stays in reference
data. New limit and Replace requests are validated before they can
touch the relevant book level.

The December 13, 2026 comparison used six paired `engine_battle` runs
on the same host with 500,000 mixed requests per run. Both builds used
unit-step books and verified identical commands and fills in each pair.
The compact-grid memory reduction applies when the configured step
exceeds one. These timing results measure the unit-step control.

| Metric | Before median | After median | Before range | After range |
| --- | ---: | ---: | ---: | ---: |
| Mixed throughput (M commands/s) | 6.43 | <span class="perf-result perf-slight-gain">6.69 <small>↑ 3.9%</small></span> | 6.17–6.53 | 6.21–6.95 |
| Limit p99 (ns) | 333.5 | 333 | 333–375 | 292–333 |
| Market p99 (ns) | 375 | <span class="perf-result perf-slight-gain">354.5 <small>↓ 5.5%</small></span> | 375 | 333–375 |
| Cancel p99 (ns) | 167 | <span class="perf-result perf-slight-loss">187.5 <small>↑ 12.3%</small></span> | 167–208 | 167–208 |
| Replace p99 (ns) | 333 | 333 | 333–334 | 292–333 |
| 4,096-fill sweep p50 (µs) | 326.1 | <span class="perf-result perf-slight-loss">350.1 <small>↑ 7.4%</small></span> | 293.9–390.5 | 269.3–469.2 |

Cancel and sweep ranges overlap. Engine and gateway tests separately
verified valid coarse-grid orders, off-grid rejection without losing
a replaced order, and the reduced number of slots. The paired results
are stored in `data/benchmarks/compact-price-grid-20261213/`. Run
`make benchmarks/engine_battle` and use seeds 42, 1729, and 8675309
with 500,000 mixed commands for each build.

## Direct realtime clock in matching

On December 13, 2026, samples inside a 4,096-fill sweep attributed 81% of
the baseline taker stacks to wall-clock reads and 11% to order-index
erases. The matcher now calls the macOS realtime clock directly,
preserving an independent epoch timestamp for each fill and reply.
The C++ system-clock path remains the fallback on other platforms.

Six alternating battle-test pairs used the same seeds, compiler flags,
and Apple M2 host. The sweep rows report the median of each trial's p50
or maximum across 16 sweeps.

| Metric | Before | After |
| --- | ---: | ---: |
| 4,096-fill sweep p50 | 295.9 µs | <span class="perf-result perf-gain"><strong>228.8 µs</strong> <small>↓ 22.7%</small></span> |
| 4,096-fill sweep trial maximum | 849.8 µs | <span class="perf-result perf-gain"><strong>531.6 µs</strong> <small>↓ 37.4%</small></span> |
| Mixed throughput | 10.47 M commands/s | <span class="perf-result perf-slight-gain">10.95 M commands/s <small>↑ 4.6%</small></span> |
| Resting add + cancel p99 (separate benchmark) | 56.6 ns | <span class="perf-result perf-slight-loss">59.2 ns <small>↑ 4.5%</small></span> |

Mixed-order p99 held within 0.5 ns across median results. The resting
add + cancel p99 ranges overlapped. A separate thread-CPU probe found
that some extreme wall-time sweeps spent substantial time off CPU.
Both builds verified 3,394,126 commands against the reference book.
The engine tests, ASan/UBSan run, and matching-gateway integration passed
with the change.

See the [battle-test profile, paired-trial plot, and reproduction commands](performance.md#4096-fill-sweep-profile-and-rerun).

## Dense participant slots

On December 12, 2026, the baseline `f1d7de2` and the dense-slot build
ran the same 100-client recovery workload in alternating order on the
same Apple M2 with PostgreSQL 16.9. The gateway resolves each authenticated
participant to a partition-local slot at login. The matching worker checks
that indexed participant ID on each command and uses the aggressor's and
resting order's slots to update account rows on fills. Previously it looked
up the participant ID for every command and both account rows on each fill.
The TCP wire format is unchanged and SHM order commands remain 64 bytes.

Each trial sent 2,200 measured orders per client, with 34 clients on ALPHA,
33 on BETA, and 33 on GAMMA. The run injects the same PostgreSQL and ingester
outages described in [100-client recovery results](#100-client-recovery-results).
Each valid trial verified 220,000 private replies, public trades, public quotes,
and REST fills. Replay from zero matched all nine PostgreSQL table hashes
within each trial.

| Metric | Before median | After median | Before range | After range |
|---|---:|---:|---:|---:|
| Private order → reply p99 (ms) | 38.06 | <span class="perf-result perf-loss">43.94 <small>↑ 15.5%</small></span> | 33.45–38.32 | 39.25–54.81 |
| Orders/s | 8,068 | <span class="perf-result perf-slight-loss">7,926 <small>↓ 1.8%</small></span> | 8,017–8,207 | 7,747–8,063 |
| REST fill p99 (s) | 21.43 | <span class="perf-result perf-slight-loss">22.68 <small>↑ 5.8%</small></span> | 20.93–22.09 | 21.65–22.76 |
| REST catch-up after last reply (s) | 19.44 | <span class="perf-result perf-slight-gain">18.71 <small>↓ 3.7%</small></span> | 16.71–20.42 | 17.15–20.65 |

Reply p99 rose in all three pairs. Throughput also fell in each pair, with
overlap across the measured ranges. REST catch-up varied in both directions.
Both builds ran substantially slower than the earlier restructure runs on
this host. The full workload measures the combined services and cannot
isolate the cost of participant lookup. One preliminary baseline attempt
ended on a public feed gap before producing measurements and was excluded.
The table includes every completed trial from the three pairs.

To reproduce, run the following from each checkout with a fresh build directory.

```sh
build_dir=$(mktemp -d)
make -j6 BIN_DIR="$build_dir" partition-services benchmarks/full_partition
data/rest-venv/bin/python -B benchmarks/history_battle.py "$build_dir"
```

Trial logs are in the ignored `data/benchmarks/dense-participant-slots-20261212/`
directory.


### Hot-path breakdown

On December 13, 2026, eight alternating pairs isolated the worker and eight
alternating pairs exercised the existing mixed TCP-to-SHM benchmark. The
baseline was `f1d7de2`. Both variants used Apple Clang 21 with C++17 `-O2`
on the same Apple M2.

The isolated harness called `MatchingWorker::execute` with a partition
snapshot, quote-depth tracking, three instruments, and 101 sparse participant
IDs. It warmed up the pools, then timed 1,250 batches of 128 commands per
trial and workload. The per-trial statistic is the median batch average.
This includes worker execution and account updates. Public publishing,
journal writes, sockets, polling, and queue waits are outside this timer.
The validation workload uses a valid participant and an invalid action
to exercise membership and rejection without a book operation.

| Workload | Metric | Before median | After median | Change | Before range | After range | After faster pairs |
|---|---|---:|---:|---:|---:|---:|---:|
| validate_reject | Median of batch averages (ns/order) | 36.13 | 35.80 | <span class="perf-result perf-slight-gain">↓ 0.9%</span> | 36.13–36.45 | 35.80–36.13 | 7/8 |
| new_limit | Median of batch averages (ns/order) | 68.69 | 68.36 | <span class="perf-result perf-slight-gain">↓ 0.5%</span> | 68.68–69.01 | 68.36–69.66 | 5/8 |
| replace | Median of batch averages (ns/order) | 83.66 | 82.03 | <span class="perf-result perf-slight-gain">↓ 1.9%</span> | 83.34–83.66 | 81.70–83.01 | 8/8 |
| cancel | Median of batch averages (ns/order) | 54.69 | 51.92 | <span class="perf-result perf-gain">↓ 5.1%</span> | 54.37–55.66 | 51.43–53.71 | 8/8 |
| one_fill | Median of batch averages (ns/order) | 104.65 | 101.56 | <span class="perf-result perf-slight-gain">↓ 3.0%</span> | 104.17–105.14 | 101.23–103.84 | 8/8 |
| sixteen_fill | Median of batch averages (ns/order) | 995.12 | 921.88 | <span class="perf-result perf-gain">↓ 7.4%</span> | 994.14–999.02 | 920.90–936.20 | 8/8 |

The isolated worker gained most on 16-fill sweeps. The differences in the
validation and New Limit medians were about one timer increment per batch.

The gateway benchmark used pre-authenticated connections and mixed New,
Cancel, and Replace frames. Each trial ran 20,000 sequential orders on
one connection and 98,304 burst orders across 24 connections. The gateway
stamp is taken before decoding and enqueueing. The interval ends when
the separate consumer observes the SHM record, so it includes ring
residence and consumer scheduling.

| Workload | Metric | Before median | After median | Change | Before range | After range | After faster pairs |
|---|---|---:|---:|---:|---:|---:|---:|
| persistent-1 | Gateway stamp → SHM receive p99 (ns) | 3,646.00 | 5,833.50 | <span class="perf-result perf-slight-loss">↑ 60.0%</span> | 542.00–8,792.00 | 666.00–7,500.00 | 3/8 |
| persistent-1 | TCP send → SHM receive p99 (ns) | 89,187.50 | 92,041.50 | <span class="perf-result perf-slight-loss">↑ 3.2%</span> | 85,334.00–108,208.00 | 84,083.00–103,792.00 | 3/8 |
| persistent-1 | Orders/s | 14,038 | 14,020 | <span class="perf-result perf-slight-loss">↓ 0.1%</span> | 13,914–14,359 | 13,901–14,081 | 1/8 |
| burst-24 | Gateway stamp → SHM receive p99 (ns) | 3,479.00 | 5,958.50 | <span class="perf-result perf-slight-loss">↑ 71.3%</span> | 791.00–7,250.00 | 1,875.00–15,875.00 | 2/8 |
| burst-24 | TCP send → SHM receive p99 (ns) | 830,709.00 | 828,083.50 | <span class="perf-result perf-slight-gain">↓ 0.3%</span> | 802,958.00–839,792.00 | 811,708.00–832,375.00 | 6/8 |
| burst-24 | Orders/s | 655,362 | 644,010 | <span class="perf-result perf-slight-loss">↓ 1.7%</span> | 626,467–663,748 | 568,110–661,578 | 2/8 |

Apple Clang's record layouts showed the new slot expanded each gateway
`Client` from 464 to 472 bytes. A scratch variant put the slot in
existing tail padding, restoring 464 bytes. Eight more alternating
pairs compared the two dense-slot layouts.

| Workload | Metric | Before median | After median | Change | Before range | After range | After faster pairs |
|---|---|---:|---:|---:|---:|---:|---:|
| persistent-1 | Gateway stamp to SHM receive p99 (ns) | 12,062.50 | 12,041.50 | <span class="perf-result perf-slight-gain">↓ 0.2%</span> | 1,166.00–13,500.00 | 542.00–14,209.00 | 3/8 |
| persistent-1 | TCP send to SHM receive p99 (ns) | 126,812.00 | 126,729.50 | <span class="perf-result perf-slight-gain">↓ 0.1%</span> | 86,250.00–139,167.00 | 85,750.00–142,250.00 | 2/8 |
| persistent-1 | Orders/s | 10,390 | 10,220 | <span class="perf-result perf-slight-loss">↓ 1.6%</span> | 9,508–14,179 | 9,813–14,033 | 2/8 |
| burst-24 | Gateway stamp to SHM receive p99 (ns) | 9,229.00 | 5,167.00 | <span class="perf-result perf-slight-gain">↓ 44.0%</span> | 708.00–64,667.00 | 2,583.00–25,250.00 | 5/8 |
| burst-24 | TCP send to SHM receive p99 (ns) | 996,500.00 | 1,021,542.00 | <span class="perf-result perf-slight-loss">↑ 2.5%</span> | 821,000.00–1,126,875.00 | 831,208.00–1,153,042.00 | 3/8 |
| burst-24 | Orders/s | 453,118 | 449,668 | <span class="perf-result perf-slight-loss">↓ 0.8%</span> | 412,030–656,333 | 433,086–660,992 | 4/8 |

The packed layout lowered the median burst stamp-to-SHM tail. The
trial ranges overlapped, and burst TCP-to-SHM p99 and throughput
showed no gain. The compact layout stayed in the test copy.

The login token and roster searches execute once per connection. On each
order the gateway still compares the wire participant ID to the authenticated
participant, then stamps the cached slot. Worker verification is
one bounds check and one indexed identity comparison. Cancel and Replace
still look up the live order and check ownership. Private reply routing
still finds the active connection by session ID. These measurements
do not explain the 100-client end-to-end p99 regression above.

The worker harness, layout reports and raw CSVs are in the ignored
`data/benchmarks/participant-hotpaths-20261213/` directory. The gateway
workload is available through `benchmarks/gateway_latency --mixed`.

### 100-client reply latency breakdown

On December 13, 2026, the same 100-client battle test sampled every eighth
ingress sequence. Each instrumented run joined 27,500 commands to their
private replies across ALPHA, BETA, and GAMMA. Timestamps used the host's
monotonic clock on the driver, gateway, and matching worker. Each column
below is one traced run. Per-stage p99s come from different orders and
should be read individually.

| Interval p99 (µs) | Pre-slot | Dense slots | Dense slots + reply wake |
|---|---:|---:|---:|
| Client send start → gateway decode start | 25,900.21 | 7,897.54 | 7,037.04 |
| Gateway decode and ingress enqueue | 8.58 | 8.29 | 8.83 |
| Order SHM wait | 8,560.58 | 5,972.00 | 6,593.33 |
| Worker execute, including trade-journal enqueue | 15.38 | 14.92 | 11.46 |
| Order journal and public publication | 2.71 | 3.04 | 1.46 |
| Private reply SHM wait | 12,709.33 | 3,589.04 | 2,966.08 |
| Gateway reply routing and send queue | 1.17 | 1.17 | 0.92 |
| Gateway send start → client reply observed | 6,598.71 | 6,664.04 | 6,605.79 |
| Order-to-reply p99 | 49,092.75 | 17,651.96 | 15,062.71 |

The traced pair reversed the earlier dense-slot p99 ordering. In the
dense-slot run, the slowest 1% of replies spent 14.36 ms on average
between client send and gateway decode, 7.79 ms in the reply ring, and
4.43 ms in the order ring. Worker execution averaged 0.14 ms in those
same tail samples. The TCP intervals include socket and scheduler delay.
The trace separates waiting from processing. The scheduler decisions
behind the variation remain unverified.

The reply-wake candidate lets the gateway sleep when its client sockets
have no work and its reply ring is empty. The worker notifies it over the
existing response control socket after publishing a result to SHM. The
candidate leaves the participant validation and fill accounting code
unchanged. The traced private reply-ring p99 fell from 3.59 to 2.97 ms,
with order-ring p99 rising from 5.97 to 6.59 ms.

The uninstrumented comparison used two clean, alternating pairs per candidate.
The reply-only result uses the final shutdown-safe build. An exploratory
reply-only pair used an earlier build. A separate pair overlapped compilation
of the order-wake candidate in the control run. Both are in the raw logs
and excluded from these medians.

**Reply wake**

| Metric | Dense slots median | Candidate median | Dense slots range | Candidate range |
|---|---:|---:|---:|---:|
| Reply p99 (ms) | 13.61 | <span class="perf-result perf-slight-loss">15.09 <small>↑ 10.9%</small></span> | 12.98–14.24 | 13.49–16.68 |
| Orders/s | 10,190 | <span class="perf-result perf-slight-gain">10,467 <small>↑ 2.7%</small></span> | 9,936–10,445 | 10,335–10,598 |
| REST catch-up (s) | 8.12 | <span class="perf-result perf-slight-loss">10.84 <small>↑ 33.5%</small></span> | 5.66–10.59 | 8.86–12.82 |

**Order and reply wake**

| Metric | Dense slots median | Candidate median | Dense slots range | Candidate range |
|---|---:|---:|---:|---:|
| Reply p99 (ms) | 13.93 | <span class="perf-result perf-slight-gain">13.33 <small>↓ 4.4%</small></span> | 13.27–14.60 | 13.20–13.45 |
| Orders/s | 10,362 | <span class="perf-result perf-loss">9,450 <small>↓ 8.8%</small></span> | 9,947–10,777 | 8,960–9,941 |
| REST catch-up (s) | 10.72 | <span class="perf-result perf-gain">7.63 <small>↓ 28.8%</small></span> | 9.70–11.74 | 7.36–7.91 |

The reply-only candidate raised p99 in both clean pairs. Waking both rings
lowered median p99 and REST catch-up time, with an 8.8% throughput cost.
Both candidates stayed in the benchmark copies. The production order path
still uses dense slots and preserves the isolated worker gains above.

Every completed trial checked 220,000 private replies, public trades,
public quotes, and REST fills, plus exact replay of nine PostgreSQL
tables after the same PostgreSQL and ingester faults. The traced builds
were separate from the production timing builds. Raw trial JSON,
profiling scripts, and candidate source diffs are in the ignored
`data/benchmarks/reply-tail-profile-20261213/` directory.


## Native build restructure

On December 12, 2026, five alternating before/after pairs compared
`708fd77` with `f1d7de2` using Apple Clang 21 on the same Apple M2
host. Both revisions built `partition-services benchmarks/full_partition`
with `make -j6` and the same C++17 `-O2` flags. Each clean build started
in an empty output directory with normal filesystem caching. Each
incremental measurement reused that output. The edited case touched
the order gateway entry point without changing its contents.

| Build phase | Before median (s) | After median (s) | Before range (s) | After range (s) | Translation units before → after |
|---|---:|---:|---:|---:|---:|
| Clean | 4.04 | <span class="perf-result perf-gain">2.16 <small>↓ 46.5%</small></span> | 3.97–4.62 | 2.13–2.54 | 17 → 13 |
| Unchanged repeat | 3.937 | <span class="perf-result perf-gain">0.034 <small>↓ 99.1%</small></span> | 3.884–3.980 | 0.033–0.039 | 16 → 0 |
| Incremental, touched order gateway source | 3.97 | <span class="perf-result perf-gain">0.62 <small>↓ 84.3%</small></span> | 3.92–4.45 | 0.61–0.63 | 16 → 1 |

In a preliminary edited-source trial, the system's GNU Make 3.81
recompiled the gateway object and skipped the relink when their
timestamps landed in the same second. The edited-source table uses
retimed trials with a 1.1 s gap before the touch. That gap is outside
the measured interval, and each timed gateway rebuild verified a new
executable timestamp.

### 100-client runtime comparison

Five alternating pairs used each revision's prebuilt binaries and the
same Python and PostgreSQL 16.9 environment. ALPHA, BETA, and GAMMA took
34, 33, and 33 clients, respectively. Each client sent 2,200 measured
orders. The workload included the same three-second PostgreSQL outage
and 1.5-second ingester outage described in
[100-client recovery results](#100-client-recovery-results).

| Metric | Before median | After median | Before range | After range |
|---|---:|---:|---:|---:|
| Private order → reply p99 (ms) | 5.19 | <span class="perf-result perf-slight-loss">5.26 <small>↑ 1.3%</small></span> | 5.15–5.23 | 5.17–71.17 |
| Orders/s | 21,675 | <span class="perf-result perf-slight-gain">21,892 <small>↑ 1.0%</small></span> | 21,508–21,859 | 7,080–22,099 |

Every valid trial checked 220,000 private replies, public trades, public
quotes, and REST fills. Replay from zero matched the nine PostgreSQL
table hashes. Mach-O `__TEXT,__text` hashes matched across the two
builds for the three native exchange services, reference shared library,
and partition benchmark driver.

Four pairs were planned. The fourth post-restructure trial passed
all correctness checks at 61.81 ms reply p99 and 7,311 orders/s.
The fifth confirmation pair reproduced the slowdown only in the
post-restructure run, at 71.17 ms and 7,080 orders/s. Both slow runs
also delivered roughly 8,600–9,200 replies/s while PostgreSQL was
offline, versus 21,465–21,869 in the first three post-restructure
trials. Both slow runs count in the table. The medians were close,
but the two tail spikes were unresolved.


To reproduce, run the same commands in both checkouts. For an incremental
sample, repeat the build in the same directory. For the edited sample,
wait past a whole-second timestamp boundary, touch the order gateway
source in that checkout, and time one more build.

```sh
build_dir=$(mktemp -d)
make -j6 BIN_DIR="$build_dir" partition-services benchmarks/full_partition
data/rest-venv/bin/python -B benchmarks/history_battle.py "$build_dir"
```

Raw build logs and trial JSON are in the ignored
`data/benchmarks/native-restructure-20261212/` directory.

## Parallel history database writes

On December 13, 2026, three alternating pairs and one final confirmation pair
compared serial and parallel ingestion on the same Apple M2 with PostgreSQL 16.9. Each trial used one
partition for ALPHA, 34 clients, one public subscriber, and 3,600 measured
orders per client. The variants shared the same native binaries. Both
variants ran the PostgreSQL and ingester outages from the
[recovery workload](#100-client-recovery-results). The exchange, clients,
PostgreSQL, ingester, and REST ran on the benchmark host.

Two ingester threads run the backoffice and market-data transactions for
the same decoded batch using separate connections. The coordinator waits
for both before moving the reference checkpoint. Batch limits and the
journal and REST paths are the same in both variants.

| Metric | Serial median | Parallel median | Serial range | Parallel range |
|---|---:|---:|---:|---:|
| REST catch-up after last reply (s) | 3.62 | <span class="perf-result perf-slight-gain">2.52 <small>↓ 30.4%</small></span> | 2.67–4.31 | 1.98–3.00 |
| Fill → REST p99 (s) | 7.31 | <span class="perf-result perf-slight-gain">7.00 <small>↓ 4.3%</small></span> | 6.25–7.63 | 6.97–7.01 |
| Checkpoint replay (s) | 3.56 | <span class="perf-result perf-gain">2.60 <small>↓ 26.7%</small></span> | 3.50–3.61 | 2.57–3.00 |
| Order → reply p99 (ms) | 4.94 | <span class="perf-result perf-slight-gain">4.47 <small>↓ 9.4%</small></span> | 4.64–5.48 | 4.41–5.06 |
| Orders/s | 9,592 | <span class="perf-result perf-slight-gain">10,767 <small>↑ 12.3%</small></span> | 8,940–10,757 | 10,200–11,700 |

Every completed trial verified 122,400 private replies, public trades,
public quotes, and REST fills. Replaying from zero matched nine committed
PostgreSQL table hashes. A PostgreSQL constraint fault separately verified
that when market data rolled back and backoffice committed, the reference
checkpoint stayed at the prior position. Retrying wrote the missing market
data and preserved the backoffice positions without duplication.

Catch-up and checkpoint replay were faster in every pair. The
final confirmation showed a smaller catch-up gain (2.67 s to 2.59 s)
and higher fill-to-REST p99 (6.25 s to 7.01 s). Throughput ranges
overlapped. The shared host limits how these results carry over to
separate exchange and ingestion machines.

Trial logs and the single-partition workload wrapper are in the ignored
`data/benchmarks/parallel-ingestion-20261213/` directory. The wrapper uses
the repository's `benchmarks/history_battle.py` workload with a single entry
in its symbol and sender lists. The directory includes the test-only port
allocation patch and reproduction commands. Run the two variants with identical native
binaries and the same workload wrapper.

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

### Two I/O workers and one sequencer

On December 13, 2026, three alternating pairs compared the current
single-loop order gateway with a two-worker prototype on one Apple M2.
Each run used one configured partition, one public subscriber, and 800
measured market orders per client. Both variants shared the matching worker,
journal writer, public distributor, and client benchmark binaries. The
exchange and load driver ran on the same host.

The two socket loops shared a listener and each owned its accepted clients.
Each worker had a command and a reply SPSC ring to the sequencer. The
sequencer chose the older gateway receive timestamp among available queue
heads, preserved FIFO within each shard, assigned the partition's sequence,
and routed private replies back to the owning worker. The prototype kept
the TCP and interprocess SHM layouts. In a separate diagnostic, the first
8,000 sequenced orders split 3,765/4,235 at 34 clients and 4,119/3,881 at
64 clients.

| Clients | Metric | One I/O loop median | Two I/O workers median | One-loop range | Two-worker range |
|---:|---|---:|---:|---:|---:|
| 34 | Order → reply p99 (ms) | 1.96 | <span class="perf-result perf-slight-gain">1.88 <small>↓ 4.1%</small></span> | 1.92–1.98 | 1.85–4.91 |
| 34 | Orders/s | 23,926 | <span class="perf-result perf-slight-gain">24,688 <small>↑ 3.2%</small></span> | 23,622–24,109 | 22,539–24,878 |
| 64 | Order → reply p99 (ms) | 3.64 | <span class="perf-result perf-slight-gain">3.50 <small>↓ 3.6%</small></span> | 3.51–3.65 | 3.33–4.03 |
| 64 | Orders/s | 24,503 | <span class="perf-result perf-slight-gain">25,252 <small>↑ 3.1%</small></span> | 24,381–24,764 | 25,196–25,301 |

At 64 clients, throughput improved in all three pairs. Reply p99 ranges
overlapped at both loads. One 34-client sharded run reached 4.91 ms p99
and is included in the table.

Separate runs with 2,600 orders per client measured total gateway process
CPU using cumulative CPU time. One core of CPU time corresponds to 100%.

| Clients | One I/O loop | Two I/O workers plus sequencer |
|---:|---:|---:|
| 34 | 85.0% | 171.7% |
| 64 | 91.2% | 188.5% |

The focused TCP test rejected a bad token and a spoofed participant. Four
concurrent sessions of the same participant reused request IDs and verified
per-session FIFO, session-private replies, and 192 contiguous global
sequence numbers. The matching and public-feed integration test passed.

The prototype stayed in the benchmark copy. The 64-client throughput gain
was about 3% for roughly twice the gateway CPU time, with inconclusive
reply p99. Raw trials, verification, and the prototype patch are stored
under the ignored `data/benchmarks/gateway-io-shards-20261213/` directory.

#### Reducing two-worker gateway CPU

A December 13, 2026 diagnostic sampled the original two-worker gateway at
64 clients and recorded per-thread CPU time and loop counters. CPU is shown
as a percentage of one core. The sequencer's empty turns moved neither a
command nor a reply. The socket-worker counts capture polls returning no
socket readiness and no buffered client input, including turns where the
worker drained replies before polling.

| Thread | CPU | Empty turns |
|---|---:|---:|
| Sequencer | 47.5% | 99.8% |
| Socket worker 1 | 71.8% | 39.7% |
| Socket worker 2 | 70.2% | 42.1% |

About 58% of sequencer stack samples were in the scheduler yield and
29% were in its control-socket poll. About 66% of each I/O worker's stack
samples were in socket polling. The original workers polled with a zero
timeout while awaiting private replies, and the sequencer retried all
three input rings during idle turns.

The tuned prototype requests a timed pause after 64 consecutive empty
sequencer turns. Each worker arms a reply notification before sleeping and
rechecks its reply ring after arming. The sequencer signals the worker over
the existing shard control socket only when it publishes to an armed ring.
The SHM record layouts, client framing, per-worker FIFO, and common
sequencer all stay the same.

| Clients | Metric | One I/O loop | Original sharded | Wake + 35 µs | Wake + 70 µs |
|---:|---|---:|---:|---:|---:|
| 34 | Order → reply p99 (ms) | 1.88 | 1.79 | <span class="perf-result perf-slight-loss">1.84 <small>↑ 2.5%</small></span> | <span class="perf-result perf-slight-gain">1.79 <small>↓ 0.4%</small></span> |
| 34 | Orders/s | 23,675 | 24,639 | <span class="perf-result perf-slight-gain">25,368 <small>↑ 3.0%</small></span> | <span class="perf-result perf-gain">27,412 <small>↑ 11.3%</small></span> |
| 34 | Gateway CPU (% of a core) | 83.3 | 173.7 | <span class="perf-result perf-gain">124.7 <small>↓ 28.2%</small></span> | <span class="perf-result perf-gain">119.1 <small>↓ 31.4%</small></span> |
| 64 | Order → reply p99 (ms) | 3.61 | 3.34 | <span class="perf-result perf-slight-loss">3.47 <small>↑ 3.7%</small></span> | <span class="perf-result perf-slight-loss">3.35 <small>↑ 0.4%</small></span> |
| 64 | Orders/s | 24,077 | 25,193 | <span class="perf-result perf-slight-gain">25,650 <small>↑ 1.8%</small></span> | <span class="perf-result perf-gain">27,641 <small>↑ 9.7%</small></span> |
| 64 | Gateway CPU (% of a core) | 90.2 | 190.6 | <span class="perf-result perf-gain">144.8 <small>↓ 24.0%</small></span> | <span class="perf-result perf-gain">139.4 <small>↓ 26.9%</small></span> |

The table uses three matched rounds of the same configured single-partition
workload as above, with 800 orders per client, account snapshots, journal
writes, one public subscriber, and the same native worker and driver binaries.
Cumulative CPU time was read before and after each workload. The pause
durations are requested values and are subject to host scheduling.

The 70 µs setting lowered gateway CPU in every matched round and retained
the 64-client throughput gain over the single I/O loop. At 64 clients,
reply p99 stayed near the original sharded result. The 35 µs setting had
a 9.27 ms p99 outlier at 64 clients. It remains in the trial data.

A longer 64-client confirmation sent 3,500 orders per client. Gateway
CPU changed from 190.8% to 139.7%, throughput from 25,155 to 27,813 orders/s,
and reply p99 from 2.81 to 2.57 ms. The tuning stayed in the benchmark copy.
The comparison used the same Apple M2 for both exchange and load driver.

Both tuned settings passed bad-token and spoof rejection, same-participant
private routing, per-session FIFO, and contiguous global sequence checks.
Both also passed the matching and public-feed integration scenario. Timing CSVs, thread profiles, exploration runs, and the scratch
patch are in the ignored `data/benchmarks/gateway-shard-cpu-20261213/`
directory.

#### Single-loop reply wake and ready-only batching

On December 13, 2026, three matched rounds compared the single I/O loop,
reply wake alone, batching alone, both together, and the tuned two-worker
gateway with its 70 µs sequencer pause. Each run used the same configured
single partition and 800 market orders per client, with private replies,
account snapshots, journal writes, and one public subscriber. All arms
used the same experimental build. Its matching worker advertised reply
wake support and signaled only when a gateway armed the response ring.

The single-loop wake arms before blocking on sockets and checks the ring
again after arming. The batch variant publishes up to 16 decoded commands
and retrieves up to 16 ready replies per cursor update. It flushes partial
batches at the end of the same socket polling turn and batches only
currently available work. A partially published prefix leaves the suffix
in FIFO order for the next enqueue. The separate sequencer pause applies
to the two-worker arm.

| Clients | Median | Single loop | Wake only | Batch only | Wake + batch | Tuned two workers |
|---:|---|---:|---:|---:|---:|---:|
| 34 | Gateway CPU (% of a core) | 83.5 | <span class="perf-result perf-slight-gain">82.9 <small>↓ 0.7%</small></span> | <span class="perf-result perf-slight-loss">86.2 <small>↑ 3.2%</small></span> | <span class="perf-result perf-slight-loss">85.7 <small>↑ 2.6%</small></span> | <span class="perf-result perf-loss">119.7 <small>↑ 43.4%</small></span> |
| 34 | Orders/s | 23,727 | <span class="perf-result perf-slight-loss">23,556 <small>↓ 0.7%</small></span> | <span class="perf-result perf-slight-gain">24,242 <small>↑ 2.2%</small></span> | <span class="perf-result perf-slight-gain">23,950 <small>↑ 0.9%</small></span> | <span class="perf-result perf-gain">27,490 <small>↑ 15.9%</small></span> |
| 34 | Order → reply p99 (ms) | 1.91 | <span class="perf-result perf-slight-loss">1.97 <small>↑ 3.4%</small></span> | <span class="perf-result perf-slight-loss">1.96 <small>↑ 2.8%</small></span> | <span class="perf-result perf-slight-loss">1.99 <small>↑ 4.6%</small></span> | <span class="perf-result perf-gain">1.74 <small>↓ 8.5%</small></span> |
| 64 | Gateway CPU (% of a core) | 90.2 | <span class="perf-result perf-slight-gain">90.0 <small>↓ 0.2%</small></span> | <span class="perf-result perf-slight-loss">92.6 <small>↑ 2.7%</small></span> | <span class="perf-result perf-slight-loss">93.0 <small>↑ 3.1%</small></span> | <span class="perf-result perf-loss">138.3 <small>↑ 53.3%</small></span> |
| 64 | Orders/s | 24,239 | <span class="perf-result perf-slight-loss">23,965 <small>↓ 1.1%</small></span> | <span class="perf-result perf-slight-gain">24,607 <small>↑ 1.5%</small></span> | <span class="perf-result perf-slight-gain">24,663 <small>↑ 1.8%</small></span> | <span class="perf-result perf-gain">27,632 <small>↑ 14.0%</small></span> |
| 64 | Order → reply p99 (ms) | 3.45 | <span class="perf-result perf-loss">3.63 <small>↑ 5.1%</small></span> | <span class="perf-result perf-loss">3.73 <small>↑ 8.0%</small></span> | <span class="perf-result perf-loss">3.63 <small>↑ 5.2%</small></span> | <span class="perf-result perf-slight-gain">3.32 <small>↓ 3.8%</small></span> |

CPU is cumulative process CPU divided by elapsed workload time, with
100% representing one core. At 64 clients, combined gateway and matching
process CPU was 143.6%, 147.7%, and 189.2% for the unchanged single loop, combined
single-loop prototype, and tuned two-worker prototype, respectively.

The combined single-loop prototype added little throughput and increased
reply p99 at both client counts. At 64 clients, the tuned two-worker version
retained a throughput and p99 advantage and used more gateway CPU. The
batch-only variant's 11.88 ms p99 run at 64 clients remains in the results.
The candidates stayed in the benchmark copy. These runs used the same
Apple M2 for the exchange processes and load driver.

The longer 64-client confirmation used 3,500 orders per client.

| Gateway | CPU (% of a core) | Orders/s | Reply p99 (ms) |
|---|---:|---:|---:|
| Single loop | 90.7 | 24,223 | 2.89 |
| Wake + batch | 93.5 | 24,700 | 2.86 |
| Tuned two workers | 138.9 | 27,811 | 2.54 |

SHM batch wraparound and backpressure, token and spoof rejection, private
reply routing, per-session FIFO, and contiguous global sequencing passed.
The matching and public-feed integration scenario also passed. Trial CSVs,
test output, and prototype diffs are in the ignored
`data/benchmarks/single-loop-wake-batch-20261213/` directory.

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
