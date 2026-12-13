---
name: simx-dev
description: Implement or debug SIMX engine, simulator, LTP, order lifecycle, build, and benchmark changes. Use for C++ development and measured latency work in the SIMX repository.
---

# Develop SIMX

Read the [project context](../../../CONTEXT.md). For changes to matching, session boundaries, or latency, also read the relevant decisions in [project memory](../../../MEMORY.md).

1. Trace the affected entry point and its callers. For matching changes, follow book levels, the live-order index, and caller-owned order pointers through execute, cancel, and replace. Preserve price-time priority and validate a replacement before unlinking its original order.
2. Choose the smallest change that covers the requested behavior. Keep integer ticks and book indexing consistent. When adding checks for external orders, use the boundary that has the required information. Keep session file I/O and startup diagnostics out of matching.
3. Run the checks for the changed path.
   - For engine and LTP changes, run `make run-test`. Add regression coverage when an existing test would miss the failure.
   - For session behavior, build `sims/sim4` and use a temporary LTP directory. Inspect the dated CSV and its latest link if publication changes. For restart changes, verify that the next run loads the previous closing prices.
   - For performance work, run the same [comparison harness](../../../benchmarks/compare.py) with the same compiler and workload against the baseline and working tree. Report engine latency separately from loop runtime. Use a short run to check that the harness works. Record measured gains and regressions in the [optimization history](../../../docs/optimizations.md).
4. Sync affected public behavior or commands with [simx-doc-sync](../simx-doc-sync/SKILL.md). Report the checks run and any verification still pending.
