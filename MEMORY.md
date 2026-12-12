# SIMX project memory

Keep durable decisions and reproducible verification notes here. Put the source map and current contracts in [CONTEXT.md](CONTEXT.md).

## Decisions worth carrying forward

- The optimization pass kept the existing dense price arrays, active-price sets, FIFO lists, and order index. It moved the trade vector out of the result, inserts a price into the active set when a level opens, and skips constructing and timestamping an internal cancel report during replace.
- Wrong-instrument cancel could dereference a missing book. An invalid-price replace could reject after removing the live order. Both defects were reproduced, fixed, and covered in [matching_engine.cpp](tests/matching_engine.cpp).
- All LTP CSVs are local data. The first run can start with every instrument at zero and emits a warning. A local seed can provide startup prices. Keep startup diagnostics and snapshot I/O outside of order processing.
- The next exchange layer is a single-owner in-process command and event API. Resolve participant ownership, cumulative fills, replace priority, and the distinction between unfilled and working quantity before defining the vendor protocol.

## Verification and known limits

- During the migration into `simx-v3`, all 132 engine checks passed. The comparison runner completed its six workloads, and a full `sim4` session with an empty LTP directory warned at startup and wrote a snapshot and latest link.
- Commit `34e73f6` is the baseline used for the initial optimization comparison. The four standard workloads time engine calls on shallow books. Their loop runtimes also include setup and cleanup. The depth harness reports batch-average latency for resting add and cancel, and per-order latency for a 16-fill sweep. Treat short runs as harness checks and record the compiler, machine, workload, and trial count for performance comparisons.
- `sims/legacy.cpp` is the legacy single-instrument driver for ALPHA and builds as `bin/main`. `sims/sim4.cpp` is the session entry point for engine and LTP work.
- Keep these existing behaviors in mind when reviewing vendor-facing changes. A same-price size reduction requeues, replace resets the current order's quantity accounting, and a partially filled market order can report unfilled quantity without a working order.
- The README contains old references to `matching_engine_docs.md`. The actual guide is [docs/matchingEngine.md](docs/matchingEngine.md). Verify documentation claims against source and tests when touching those sections.
