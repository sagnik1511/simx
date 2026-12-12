---
name: simx-review
description: Review SIMX diffs or audit matching correctness, order lifetime, LTP recovery, and latency regressions. Use when asked for findings or independent verification.
---

# Review SIMX

Read the [project context](../../../CONTEXT.md) and identify the requested diff or audit scope. Use [project memory](../../../MEMORY.md) to distinguish a regression from an existing limitation. Trace the normal caller before judging a private implementation.

- For execution, check best-price and FIFO behavior, partial fills across levels, book/index consistency after a level empties, and caller ownership of resting orders and returned trades.
- For cancel and replace, check whether a rejected operation leaves the original order live. Include the instrument in the lookup reasoning and verify quantity and priority semantics after a successful replace.
- For LTP, verify startup with a missing or partial CSV, the last execution in a sweep, carry-forward for idle instruments, and the latest link after close. Exercise filesystem behavior in a temporary directory.
- For latency, distinguish an observed regression from a plausible cost. Check that comparisons use the same workload and compiler settings. Review allocations, clock reads, and logging when a diff touches the order path.

Report actionable findings by severity with the affected file and line, the failing scenario, and observed or inferred impact. Call out significant behavior that remains unverified. Keep the working tree as-is for review-only requests.
