---
name: simx-opz
description: Profile and optimize SIMX by removing repeated work across C++ modules, sockets, shared-memory rings, journals, PostgreSQL, and FastAPI while preserving service contracts and measuring end-to-end effects.
---

# Optimize SIMX

Read [project context](../../../CONTEXT.md), [optimization history](../../../docs/optimizations.md), and the relevant service guide. Identify the revision and normal entry point. For a full-repo pass, trace the paths below before choosing changes.

| Path | Measure |
|---|---|
| TCP order gateway → SHM → matching → private TCP reply | Decode, poll and wake-up work, queue residence, matching time, order-to-reply tails and throughput |
| Matching → public SHM → feed distributor → subscribers | Trade and quote encoding, snapshot and gap recovery, fan-out and subscriber delivery |
| Matching → journal → PostgreSQL → REST | Journal writer, ingestion and replay, statement and connection counts, query and serialization time, fill visibility and catch-up |
| Startup, shutdown, and tools | Book and index warmup, LTP I/O, startup handoffs, repeated build or benchmark work |

## Remove the work at its source

Count calls or profile a representative workload first. Follow values to their consumers and look for repeated scans, decoding, copying, wake-ups, database round trips, or rewriting unchanged state. Check whether the caller already computed what the callee needs. Fix the first redundant operation in the normal path before adding a wrapper or moving the same work elsewhere.

- Preserve price-time priority, order ownership, session routing, private/public separation, and SHM backpressure. Preserve the independent trade and quote streams and quote recovery after public gaps.
- Keep file and database I/O off the matching thread. Preserve journal ordering, idempotent replay, and the checkpoint boundary after committed downstream writes.
- Keep non-API code small and direct. Use existing facilities and avoid additional daemons, dispatch layers, or caches unless measurements justify them. If reuse needs cached state, identify the key, owner, bound, invalidation and restart behavior.
- Treat moving cost into another service, delaying visibility, or changing delivery, durability, timeout or priority semantics as a tradeoff. Measure it at the client and at the affected boundary.

## Verify and record

Keep inputs, build flags, host, sender/subscriber counts, and timing boundaries fixed. Use [engine comparison](../../../benchmarks/compare.py), [partition benchmark](../../../benchmarks/full_partition.py), or [history pipeline benchmark](../../../benchmarks/history_pipeline.py) where they exercise the change. Match the workload to the optimization. Use the [journal scan benchmark](../../../benchmarks/history_scan.py) for idle archive scanning and measure order-to-reply latency when changing the order path. Report per-stage measurements and include p99, throughput and visibility when the affected service changes those outcomes. Check repeated runs before interpreting small shifts.

Run affected correctness checks from [project context](../../../CONTEXT.md). Confirm replay, appends, partial records and disconnect behavior when relevant. Keep proven changes, record regressions and inconclusive trials in [optimizations.md](../../../docs/optimizations.md), and use [simx-doc-sync](../simx-doc-sync/SKILL.md) for documented changes. Preserve existing edits and leave new work unstaged unless asked otherwise.
