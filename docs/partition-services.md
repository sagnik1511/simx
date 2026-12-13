# Partition configuration and REST services

SIMX starts the same three C++ services for each configured partition: an
order gateway, a matching worker, and a public market-data distributor. A
contract belongs to one partition. Clients discover its order and feed ports
via REST, then open the corresponding TCP connections. The matching worker
rejects commands for contracts owned by other partitions.

Order IDs, ingress sequences, and public feed sequences are partition-local.
Keep the partition ID alongside an exchange order ID when looking up or
cancelling an order. Each public feed sends snapshots only for its own
contracts.

[![A client discovers ALPHA via REST and opens its TCP connections directly to partition 0. Partition 1 serves BETA independently. Both partitions supply PostgreSQL through journal ingestion.](diagrams/partition-routing.svg)](diagrams/partition-routing.svg)

## Start one or more partitions

The [sample configuration](https://github.com/sagnik1511/simx/blob/main/services/partitions.example.json)
shows two partitions. Use one entry for a single partition. Paths in the JSON
are relative to the configuration file. Use a valid trading date, globally
unique contract assignments, and distinct TCP ports. Price grids are configured per assigned symbol. For example:

```json
{
  "price_multipliers": {"ALPHA": "0.01"},
  "tick_sizes": {"ALPHA": "0.05"}
}
```

SIMX derives an unsigned ALPHA step of 5 wire units. The decimal tick size
must divide exactly by the price multiplier. An unsigned integer in
`tick_sizes` directly sets the wire step. Defaults are one wire unit and
a multiplier of `"1"`. For compatibility, a decimal-string tick size
without a multiplier entry uses the older behavior of one wire unit
and that decimal as the multiplier.

From the repository root, build the native services and create the local
Python environment.

```sh
make partition-services
python3 -m venv data/rest-venv
data/rest-venv/bin/python -m pip install -r requirements-rest.txt
```

Use the existing [gateway credentials file format](order-gateway.md#session-authentication-and-limits).
For a fresh local setup, create `data/credentials` with an owner-only token
for participant 7. The example below refuses to overwrite an existing file.

```sh
mkdir -p data
(umask 077; set -C; python3 -c 'import secrets; print(7, secrets.token_hex(32))' > data/credentials)
cp -n services/partitions.example.json data/partitions.json
```

Edit the trading date and assignments in `data/partitions.json`. Set up and
start the [PostgreSQL history ingester](postgres-history.md). Run the
partition launcher in one terminal and the REST service in another.

```sh
data/rest-venv/bin/python -m services.run_partitions data/partitions.json
```

```sh
SIMX_CONFIG=data/partitions.json data/rest-venv/bin/python -m uvicorn \
  services.rest:create_app --factory --host 127.0.0.1 --port 8000
```

The launcher uses the standard single-loop order gateway. For the optional
two-worker executable, see [experimental gateway setup](order-gateway.md#experimental-two-worker-gateway).

## Reference API

| Request | Response |
|---|---|
| `GET /v1/partitions` | Partition IDs, contract symbols, order ports, feed ports, and trading date |
| `GET /v1/contracts` | Contract routing and the latest reference data for every configured contract |
| `GET /v1/contracts/{symbol}` | Reference data for one contract, or HTTP 404 |

```sh
curl http://127.0.0.1:8000/v1/contracts/ALPHA
```

Each contract in the list and detail responses has a `partition` object with
`partition_id`, `order_port`, and `feed_port`. These values come from the
configured partition and are available even when the worker is offline.
Existing clients can still read the same fields at the top level.

Each contract returns `price_multiplier` and unsigned `tick_size` in wire units. Matching uses the unsigned step to check
limit prices and index the book. REST archives the grid with the
trading session.

`ltp` is the last traded price in unsigned wire units. Before the first execution,
it is the opening LTP loaded by the worker, or zero if the price is missing.
`traded_quantity` sums executed quantity. `ttv` is total traded value,
the sum of execution price in wire units multiplied by executed quantity. Each
trade counts once. `last_trade_ns` is the last execution timestamp in Unix
epoch nanoseconds and is null until the first trade. The day is the configured
trading session, independent of the wall-clock midnight of the API host.

The ingester publishes static routing before the worker starts. Live values
are null until an open session record is ingested. A clean close records
`session_state=closed` in PostgreSQL. Session state reflects the last
ingested lifecycle record.

## Account API

`GET /v1/accounts/me` takes a participant's existing 32-byte token as a
hex-encoded HTTP bearer credential. The response contains that participant's
bought, sold, and net quantities by contract across the configured
partitions. Both sides of every execution update the account engine, including
the resting side. Authentication failures return HTTP 401. The API returns
HTTP 503 when PostgreSQL is unavailable or a configured partition has not opened.
The positions are session-level fill totals. Cash balances, fees, risk
limits, realized PnL, and opening positions are outside this implementation.

```sh
token=$(awk '$1 == 7 {print $2}' data/credentials)
curl -H "Authorization: Bearer $token" http://127.0.0.1:8000/v1/accounts/me
```

## Session behavior

The launcher keeps LTP files under `runtime_dir/<partition_id>/ltp/` and
writes a native snapshot and journal per partition and trading date. REST
reads the typed PostgreSQL tables populated by the journal ingester. Stop
sending orders and wait for private replies before stopping the launcher.

[![Opening prices come from the latest CSV or seed. Fills update LTP, and a clean close writes a dated CSV and points the latest link to it for the next session.](diagrams/ltp-session-rollover.svg)](diagrams/ltp-session-rollover.svg)

LTP CSVs store unsigned wire units. When changing the step or
multiplier, seed a fresh runtime with prices on the new grid. Startup
rejects an opening LTP that is off-grid for a configured symbol.

At startup, the engine falls back to `ltp_seed.csv` if it cannot open
`ltp_latest.csv`. Missing symbols start at zero.

A second session with the same runtime directory, partition ID, and date
is refused to protect existing snapshots and journals. For a fresh
simulation, use a new trading date or a separate runtime directory.
Initialize PostgreSQL history for the new configuration before starting its
ingester. Each runtime has its own PostgreSQL schemas and can reuse dates
and partition IDs on the same PostgreSQL instance.
See [PostgreSQL history](postgres-history.md) for the table layout, query
endpoints, and test prerequisites.
