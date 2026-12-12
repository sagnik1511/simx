---
name: simx-review
description: Review SIMX diffs or the full project for correctness, service lifecycle, regressions, formatting, and Pylint findings. Fix clear issues when the review includes edits.
---

# Review SIMX

Read the [project context](../../../CONTEXT.md) and identify the requested diff or audit scope. Use [project memory](../../../MEMORY.md) to distinguish a regression from an existing limitation. Trace the normal caller before judging a private implementation.

- For execution, check best-price and FIFO behavior, partial fills across levels, book/index consistency after a level empties, and caller ownership of resting orders and returned trades.
- For cancel and replace, check whether a rejected operation leaves the original order live. Include the instrument in the lookup reasoning and verify quantity and priority semantics after a successful replace.
- For LTP, verify startup with a missing or partial CSV, the last execution in a sweep, carry-forward for idle instruments, and the latest link after close. Exercise filesystem behavior in a temporary directory.
- For latency, distinguish an observed regression from a plausible cost. Check that comparisons use the same workload and compiler settings. Review allocations, clock reads, and logging when a diff touches the order path.
- Trace service boundaries from TCP session and SHM command to matching, public publication, replay and REST. Check partition ownership, account isolation, queue pressure, shutdown, idempotence and transactions across the three databases. Use disposable sockets, LTP directories and PostgreSQL for reproduction.

## Formatting and Pylint

Check maintained files in the requested scope. Include untracked source when reviewing a working-tree change. Exclude generated files, datasets and virtual environments. For a repository review, check all Python under `services`, `tests` and `benchmarks`.

```sh
ruff format --check --line-length 100 services tests benchmarks
ruff check services tests benchmarks
PYTHONPATH="$PWD/benchmarks:$PWD/tests" python -m pylint --persistent=n --reports=n \
  services tests/*.py benchmarks/*.py
```

Use a development environment with the project's REST dependencies and
Pylint installed. Check changed C++ with `clang-format --dry-run --Werror`
using the repository style or `--fallback-style=LLVM`. For a full audit, report
existing C++ formatting drift separately. When fixes are requested, run
`ruff format --line-length 100` on the selected Python files, and keep
C++ formatting changes to the affected code unless broader reformatting
was requested. Follow useful Pylint warnings through their callers and fix
verified problems. Use a narrow, reasoned suppression only for a verified
false positive. Report the full Pylint result and any separate errors-only
check distinctly.

Report actionable findings by severity with the affected file and line, the failing scenario, and observed or inferred impact. Call out significant behavior that remains unverified. Keep the working tree as-is for review-only requests.
