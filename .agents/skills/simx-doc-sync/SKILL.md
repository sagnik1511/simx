---
name: simx-doc-sync
description: Synchronize SIMX guides with a code, test, or build change. Use for code-to-doc reviews and updates to engine contracts, simulator commands, LTP formats, diagrams, and benchmark notes.
---

# Sync SIMX documentation with code

Read the [project context](../../../CONTEXT.md) and identify the working-tree changes, commit, or range being documented. For a focused sync, follow the affected code and linked guides. Broaden the review when a repository-wide audit is requested.

1. Read the changed public path and its tests. Trace order behavior through the engine header and implementation, startup and close behavior through `ltp.cpp` and `sim4.cpp`, and run commands through the [Makefile](../../../Makefile) or benchmark CLI.
2. Update the canonical guide first. Use the [README](../../../README.md) for supported entry points, invocation, and project status. Use the [matching engine guide](../../../docs/matchingEngine.md) for order semantics, data structures, and benchmark methodology. Check affected examples, cross-links, and diagrams against the updated code.
3. Keep optimization measurements in [performance and benchmarking](../../../docs/performance.md). Organize entries by optimization and include the change, matched before/after workload, results, reproduction commands, correctness verification, and limits. Preserve historical hardware, revisions, and timing boundaries. Distinguish engine latency from loop runtime and reported gains from changes that have not been measured. Describe planned gateway and SDK features as plans until their entry points exist.
4. Check relative links and changed anchors. Verify changed commands with a Make dry run or a small invocation as appropriate. Run a session example with a temporary LTP directory if it writes snapshots. For documentation-only scope, report code defects or unclear behavior with the source location and verification result.

Summarize the documentation changes, checks run, and anything users still need to verify.
