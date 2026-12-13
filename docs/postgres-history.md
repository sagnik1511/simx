# PostgreSQL history

The configured C++ matching workers write typed order, market and lifecycle
records to a journal per partition and trading date. A separate ingester
batches these records into PostgreSQL. Live and historical REST responses
query PostgreSQL. The TCP order gateway and public feed distributor keep
their existing interfaces.

## Databases and tables

| Database | Tables | Contents |
|---|---|---|
| `simx_refdata` | `partitions`, `contracts`, `sessions`, `journal_checkpoints` | Routing and ports, contract symbols and opening prices, trading session lifecycle, and ingestion progress |
| `simx_backoffice` | `participants`, `order_events`, `executions`, `positions` | Participant IDs, accepted and rejected commands processed by matching, both private sides of each fill, and cumulative session quantities |
| `simx_marketdata` | `trades`, `quotes`, `contract_totals` | Public executions, top-of-book changes, and live LTP, volume, and traded value per contract |

The repository stores the DDL in `services/sql/refdata.sql`,
`services/sql/backoffice.sql`, and `services/sql/marketdata.sql`. Prices,
quantities, IDs, and timestamps have explicit columns. PostgreSQL
`numeric` preserves unsigned 64-bit values and exact aggregated tick
notional. Public market tables contain no participant or order IDs.

## Run the history process

With PostgreSQL available, provision the three databases once using an
authorized setup role. The example assumes a local PostgreSQL role and
server that accept the default `createdb` connection.

```sh
createdb simx_refdata
createdb simx_backoffice
createdb simx_marketdata
```

Set `SIMX_HISTORY_DSN` for the same PostgreSQL server in the ingester and
REST shells. The application switches database names for each domain. Within each
database, it selects a schema from the resolved absolute path of the
configuration's `runtime_dir`. This keeps checkpoints, reference data,
trades and account history separate when runtimes reuse a date and
partition ID. Use the same runtime path when advancing the trading date
to keep its history available.

The setup role needs permission to create schemas. If you use separate
roles, grant the ingester and REST role access to the runtime schemas and
their tables. The ingester also needs `TEMP` on `simx_backoffice` and
`simx_marketdata` for connection-local staging tables.

```sh
export SIMX_HISTORY_DSN='host=127.0.0.1 port=5432 dbname=postgres'
data/rest-venv/bin/python -m pip install -r requirements-rest.txt
data/rest-venv/bin/python -m services.history --init data/partitions.json
data/rest-venv/bin/python -m services.history data/partitions.json
```

Then start the [partition launcher and REST service](partition-services.md)
with the same partition configuration. The ingester also accepts `--once`
to process available rows and exit. PostgreSQL can be restarted while the
workers keep appending journal records. The ingester resumes from its last
committed ordinal for each partition and day. Each ingester remembers the
last consumed extent of unchanged journal files and checks PostgreSQL
again when a file changes or the ingester reconnects. Stop the long-running
ingester before manually rewinding checkpoints, then replay with a new
process.

### Upgrade or relocate a runtime

Stop the old ingester. Run `--init data/partitions.json` with the target
configuration, then run `services.history --once data/partitions.json`
with the same Python interpreter to rebuild history from that runtime's
existing journals. Restart the ingester and REST with the target
configuration. Pre-upgrade rows in PostgreSQL's `public` schemas are
preserved. The replay restores the dates whose journals are available in
the runtime directory. A different resolved path uses a new schema, so
use the same initialization and replay procedure after a directory move.

Rerun `services.history --init` for each existing runtime schema before
starting the updated REST service or ingester. The migration preserves
the old decimal `tick_size` column as `price_multiplier` and adds
`tick_size_units` with a default of 1. Older journals likewise replay
with a one-unit step. New contract journal records persist both values
so archived REST responses use the original session grid.

## Historical REST queries

Use `trading_date=YYYY-MM-DD` on the following routes.

| Request | Rows returned |
|---|---|
| `GET /v1/history/sessions` | Session lifecycle by partition |
| `GET /v1/history/contracts` | Archived contract assignments and opening LTP |
| `GET /v1/history/contracts/{symbol}` | Opening and latest LTP, traded quantity, and TTV |
| `GET /v1/history/trades?symbol=ALPHA` | Anonymous trades, ordered by journal ordinal |
| `GET /v1/history/quotes?symbol=ALPHA` | Top-of-book changes |
| `GET /v1/history/accounts/me/orders` | The authenticated participant's order events |
| `GET /v1/history/accounts/me/executions` | The authenticated participant's private fill sides |
| `GET /v1/history/accounts/me/positions` | The authenticated participant's positions from the day's fills |

Market queries accept `after_seq` and `limit`. Order and execution queries
accept `offset` and `limit`. Use the bearer token accepted by
`/v1/accounts/me` for all private queries.

## Ingestion behavior

The history stream reads the native journal instead of consuming from the
public feed's single-reader SHM ring. A public quote recovery or feed loss
therefore does not discard history. The journal writer runs on a separate
thread. If its bounded queue fills, matching waits for space. Orders are
acknowledged before PostgreSQL commits, and an abrupt worker failure can
lose entries that have not reached the journal.

The ingester keeps one journal batch in flight. Backoffice and market data
write in parallel, each on its own PostgreSQL connection and transaction.
The ingester keeps the reference lock until both transactions finish and
advances the checkpoint only after both commit. If either transaction fails, replay starts from the prior checkpoint and
applies the missing writes. After 100 ms without
journal writes, the ingester can read up to 8,192 records per batch to
drain a backlog. Active journals keep the 2,048-record limit. The ingester
uses `COPY` to stage order, execution, trade, and quote payloads. Each
merge applies the batch's common trading date and partition ID once.
Set-based SQL applies these rows and updates totals from newly inserted
records. Keys based on trading
date, partition ID, and journal ordinal make retries idempotent. Positions
and traded totals are updated in the same database transactions as their
new execution and trade rows. REST data can trail matching while batches are
in flight, and reads across the three databases can observe different
commit points.

[![The ingester reads a batch from the saved offset and runs backoffice and market data transactions in parallel. The checkpoint advances after both commit. A failure replays the same batch and skips rows that already committed.](diagrams/history-checkpoint.svg)](diagrams/history-checkpoint.svg)

History begins when a worker starts with this journal enabled. Old LTP files
carry opening prices forward and do not contain historical trade or quote
rows. A session with no clean-close record has no recorded close time.

The integration test uses an isolated PostgreSQL cluster. Put
`initdb`, `pg_ctl` and `createdb` on `PATH` before running it.

```sh
make run-partition-services-test PYTHON=data/rest-venv/bin/python
```
