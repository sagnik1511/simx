# Working on SIMX

Read [CONTEXT.md](CONTEXT.md) for the source map, runnable entry points, and current engine contract. Read [MEMORY.md](MEMORY.md) when working on matching, benchmarking, or session startup and close.

## Repository skills

- Use [simx-dev](.agents/skills/simx-dev/SKILL.md) for implementation, debugging, and performance work.
- Use [simx-opz](.agents/skills/simx-opz/SKILL.md) for measured runtime optimization and repeated work across module and service boundaries.
- Use [simx-review](.agents/skills/simx-review/SKILL.md) to review a diff or audit engine correctness, performance, or lifecycle behavior.
- Use [simx-doc-sync](.agents/skills/simx-doc-sync/SKILL.md) when an API, command, data format, or documented behavior changes.

## Working conventions

- Leave edits unstaged and uncommitted unless the user explicitly asks. Keep local datasets and generated LTP snapshots under the ignored `data/` directory.
- Keep LTP file I/O and startup diagnostics at session boundaries. Measure changes to order processing with the existing harness before making latency claims.
- Use the Make targets in [CONTEXT.md](CONTEXT.md). For session verification, pass a temporary LTP directory so the run can publish its snapshot without writing to local trading data.
