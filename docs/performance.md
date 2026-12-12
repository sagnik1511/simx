# Performance and benchmarking

[Project overview](../README.md) · [Engine guide](matchingEngine.md) · [Project context](../CONTEXT.md)

Commands in this guide run from the project root. Each measurement describes the workload and revision that produced it. The runs below used an Apple M2 with macOS 26.7.3, Apple Clang 21, and C++17 `-O2`. They measure in-process matching and exclude gateway and network latency.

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
[sweep driver](../benchmarks/sweep_profile.cpp). Sample shares refer to the taker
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

### Reproduction and verification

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

On December 12, 2026, [the warmup benchmark](../benchmarks/warmup.cpp) ran with lazy and preallocated books in the same build. Three runs alternated order and measured 96 first resting orders per mode per run. A separate phase inserted 65,536 live orders per mode against a book already allocated in both modes. First-order percentiles are medians of the three runs.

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

The [comparison harness](../benchmarks/compare.py) builds the same benchmark sources against both versions and alternates run order. Standard latency figures time individual engine calls. Loop runtime includes setup and cleanup. Resting add/cancel percentiles use averages over batches of 256 pairs, and the 16-fill sweep times one taker order.

## Recording future changes

- Add an entry by optimization. Describe the implementation, exact before and after revisions, workload and timing boundaries, paired results, tradeoffs, and correctness checks.
- Hold the machine, compiler, flags, and workload constant across a comparison. Record p50, p99, and p99.9 where the sample size supports them. Keep raw runs under the ignored `data/` directory.
- Use a separate profiling pass for attribution. Report an unmeasured change as such and include any noisy or worsened metric so it can be checked in the next matched run.

## Next measurements

1. Measure pooled order-index and price-level storage on the sweep and resting add/cancel paths. Track allocations per order, retained memory, and p99.9.
2. Decide what order and trade timestamps represent, then re-profile cancel and sweep when testing a different timestamp strategy.
3. Add a paced multi-instrument workload before setting an exchange latency target. Once the vendor gateway exists, report end-to-end latency separately from engine-call latency.
