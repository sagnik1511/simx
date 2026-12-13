"""Replay native SIMX partition journals into three PostgreSQL databases."""

import argparse
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor, wait
from contextlib import ExitStack
from datetime import date
from decimal import Decimal
import logging
import os
from pathlib import Path
import signal
from struct import Struct
from threading import Event
from time import time_ns

import psycopg
from psycopg import sql

from .config import Config, bin_path, load_config
from .history_db import BACKOFFICE, MARKETDATA, REFDATA, connect, history_schema
from .native import NativeSnapshots

SCHEMAS = {REFDATA: "refdata", BACKOFFICE: "backoffice", MARKETDATA: "marketdata"}
HEADER = Struct("=Q")
RECORD = Struct("=20Q")
FORMAT = 0x53494D584A000001
BATCH = 2048
BACKLOG_BATCH = 8192
IDLE_POLL_SECONDS = 0.1
QUIET_NS = int(IDLE_POLL_SECONDS * 1_000_000_000)

BASE = "trading_date partition_id"
KEY = f"{BASE} journal_seq"
COLUMNS = {
    "contracts": f"{BASE} instrument_id symbol opening_ltp tick_size_units price_multiplier",
    "participants": f"{BASE} participant_id",
    "order_events": f"{KEY} ingress_sequence response_ns instrument_id participant_id session_id "
    "request_id requested_order_id order_id action side kind price_ticks quantity "
    "status reject_reason filled_quantity working_quantity gateway_receive_ns",
    "executions": f"{KEY} side trade_id event_ns instrument_id price_ticks quantity participant_id "
    "order_id aggressor_ingress_sequence",
    "trades": f"{KEY} trade_id event_ns instrument_id price_ticks quantity",
    "quotes": f"{KEY} feed_sequence event_ns instrument_id bid_price_ticks bid_quantity "
    "ask_price_ticks ask_quantity",
}


def init_tables(dsn: str, schema: str = "public"):
    """Initialize the runtime schema in each provisioned history database."""
    for database, source in SCHEMAS.items():
        with connect(dsn, database, schema) as connection, connection.transaction():
            connection.execute(
                sql.SQL("CREATE SCHEMA IF NOT EXISTS {}").format(sql.Identifier(schema))
            )
            connection.execute((Path(__file__).parent / "sql" / f"{source}.sql").read_text())


def insert(connection, table, rows):
    """Insert keyed rows and ignore rows already committed by an earlier replay."""
    if not rows:
        return
    columns = COLUMNS[table].split()
    command = sql.SQL("INSERT INTO {} ({}) VALUES ({}) ON CONFLICT DO NOTHING").format(
        sql.Identifier(table),
        sql.SQL(", ").join(map(sql.Identifier, columns)),
        sql.SQL(", ").join(sql.Placeholder() for _ in columns),
    )
    with connection.cursor() as cursor:
        cursor.executemany(command, rows)


# Each staging writer has one operation.
class BatchTable:  # pylint: disable=too-few-public-methods
    """Stage event columns and apply their shared date and partition at merge time."""

    def __init__(self, connection, table, apply_sql=None):
        columns = sql.SQL(", ").join(map(sql.Identifier, COLUMNS[table].split()[2:]))
        destination = sql.Identifier(table)
        name = "ingest_" + table
        stage = sql.Identifier("pg_temp", name)
        connection.execute(
            sql.SQL(
                "CREATE TEMP TABLE {} ON COMMIT DELETE ROWS AS SELECT {} FROM {} WITH NO DATA"
            ).format(
                sql.Identifier(name),
                columns,
                destination,
            )
        )
        self.connection = connection
        self.copy = sql.SQL("COPY {} ({}) FROM STDIN").format(stage, columns)
        insert_rows = sql.SQL(
            "INSERT INTO {} (trading_date, partition_id, {}) "
            "SELECT %s, %s, {} FROM {} ON CONFLICT DO NOTHING"
        ).format(
            destination,
            columns,
            columns,
            stage,
        )
        self.apply = (
            sql.SQL("WITH inserted AS ({} RETURNING *) ").format(insert_rows) + apply_sql
            if apply_sql is not None
            else insert_rows
        )

    def write(self, rows, session):
        """Copy a batch into staging and merge it in the caller's transaction."""
        if not rows:
            return
        with self.connection.cursor() as cursor:
            with cursor.copy(self.copy) as copy:
                for row in rows:
                    copy.write_row(row)
            cursor.execute(self.apply, session)


def publish_config(connection, config: Config):
    """Publish routing and verify it agrees with any existing session."""
    day = date.fromisoformat(config.trading_date)
    partitions = {(p.partition_id, p.order_port, p.feed_port) for p in config.partitions}
    contracts = {
        (
            partition.partition_id,
            contract.instrument_id,
            contract.symbol,
            contract.tick_size_units,
            contract.price_multiplier,
        )
        for partition in config.partitions
        for contract in partition.contracts
    }
    with connection.transaction(), connection.cursor() as cursor:
        cursor.executemany(
            "INSERT INTO partitions VALUES (%s, %s, %s, %s) ON CONFLICT DO NOTHING",
            [(day, *row) for row in partitions],
        )
        insert(
            connection,
            "contracts",
            [
                (day, partition, instrument, symbol, None, tick_size, multiplier)
                for partition, instrument, symbol, tick_size, multiplier in contracts
            ],
        )
        stored_partitions = connection.execute(
            "SELECT partition_id, order_port, feed_port FROM partitions WHERE trading_date=%s",
            (day,),
        ).fetchall()
        stored_contracts = connection.execute(
            "SELECT partition_id, instrument_id, symbol, tick_size_units, price_multiplier "
            "FROM contracts WHERE trading_date=%s",
            (day,),
        ).fetchall()
        if partitions != {tuple(row.values()) for row in stored_partitions} or contracts != {
            tuple(row.values()) for row in stored_contracts
        }:
            raise ValueError(
                "Stored routing or price grids for this trading date differ from the configuration"
            )


# Only newly inserted trade and execution rows contribute to the aggregates.
# The source rows and totals commit together in their respective databases.
TRADE_TOTALS = sql.SQL("""
    , totals AS (
        SELECT trading_date, partition_id, instrument_id,
               SUM(quantity) AS traded_quantity, SUM(quantity * price_ticks) AS ttv
        FROM inserted GROUP BY trading_date, partition_id, instrument_id
    ), latest AS (
        SELECT DISTINCT ON (trading_date, partition_id, instrument_id)
               trading_date, partition_id, instrument_id,
               price_ticks AS ltp, event_ns AS last_trade_ns, journal_seq AS last_journal_seq
        FROM inserted ORDER BY trading_date, partition_id, instrument_id, journal_seq DESC
    )
    INSERT INTO contract_totals
        (trading_date, partition_id, instrument_id, traded_quantity, ttv, ltp, last_trade_ns, last_journal_seq)
    SELECT trading_date, partition_id, instrument_id, traded_quantity, ttv, ltp, last_trade_ns, last_journal_seq
    FROM totals JOIN latest USING (trading_date, partition_id, instrument_id)
    ON CONFLICT (trading_date, partition_id, instrument_id) DO UPDATE SET
        traded_quantity = contract_totals.traded_quantity + EXCLUDED.traded_quantity,
        ttv = contract_totals.ttv + EXCLUDED.ttv,
        ltp = CASE WHEN EXCLUDED.last_journal_seq > contract_totals.last_journal_seq
                   THEN EXCLUDED.ltp ELSE contract_totals.ltp END,
        last_trade_ns = CASE WHEN EXCLUDED.last_journal_seq > contract_totals.last_journal_seq
                             THEN EXCLUDED.last_trade_ns ELSE contract_totals.last_trade_ns END,
        last_journal_seq = GREATEST(contract_totals.last_journal_seq, EXCLUDED.last_journal_seq)
""")

POSITIONS = sql.SQL("""
    INSERT INTO positions
        (trading_date, partition_id, participant_id, instrument_id, bought_quantity, sold_quantity)
    SELECT trading_date, partition_id, participant_id, instrument_id,
           SUM(CASE WHEN side=1 THEN quantity ELSE 0 END),
           SUM(CASE WHEN side=2 THEN quantity ELSE 0 END)
    FROM inserted GROUP BY trading_date, partition_id, participant_id, instrument_id
    ON CONFLICT (trading_date, partition_id, participant_id, instrument_id) DO UPDATE SET
        bought_quantity = positions.bought_quantity + EXCLUDED.bought_quantity,
        sold_quantity = positions.sold_quantity + EXCLUDED.sold_quantity
""")


def _read_records(path, offset, batch_limit):
    with path.open("rb") as journal:
        signature = journal.read(HEADER.size)
        if len(signature) < HEADER.size:
            return None
        if HEADER.unpack(signature)[0] != FORMAT:
            raise ValueError(f"Unrecognized SIMX journal format in {path}")
        journal.seek(offset * RECORD.size, os.SEEK_CUR)
        data = journal.read(batch_limit * RECORD.size)
    return memoryview(data)[: len(data) // RECORD.size * RECORD.size]


# The scanner owns scheduling. An ingester only commits a journal batch.
# An ingester owns connection references, their staging tables, and its scan state.
class Ingester:  # pylint: disable=too-few-public-methods,too-many-instance-attributes
    """Replay partition journals into the three history databases."""

    def __init__(self, connections, native: NativeSnapshots, schema: str = "public", *, writers):
        self.reference, self.backoffice, self.marketdata = connections
        self.native = native
        self.schema = schema
        self.writers = writers
        # Remember consumed file extents for this database connection. A new
        # connection or replay starts with the durable checkpoints again.
        self.settled_journals: dict[Path, tuple[int, int, int, int]] = {}
        self.tables = {
            "order_events": BatchTable(self.backoffice, "order_events"),
            "executions": BatchTable(self.backoffice, "executions", POSITIONS),
            "trades": BatchTable(self.marketdata, "trades", TRADE_TOTALS),
            "quotes": BatchTable(self.marketdata, "quotes"),
        }

    def ingest(
        self, path: Path, trading_date: date, partition_id: int, batch_limit: int
    ) -> int | None:
        """Commit one journal batch and advance its durable checkpoint."""
        session = (trading_date, partition_id)
        with self.reference.transaction():
            lock = self.reference.execute(
                "SELECT pg_try_advisory_xact_lock(hashtextextended(%s, 0)) AS acquired",
                (f"{self.schema}:{trading_date}:{partition_id}",),
            ).fetchone()
            if not lock["acquired"]:
                return None
            checkpoint = self.reference.execute(
                "SELECT record_count FROM journal_checkpoints "
                "WHERE trading_date=%s AND partition_id=%s",
                session,
            ).fetchone()
            offset = checkpoint["record_count"] if checkpoint else 0
            records = _read_records(path, offset, batch_limit)
            if records is None:
                return None
            count = len(records) // RECORD.size
            if not count:
                return 0

            rows, opened, closed = self._decode(records, path, session, offset)

            self._write_downstream(rows, session)
            with self.reference.cursor() as cursor:
                cursor.executemany(
                    """INSERT INTO contracts
                           (trading_date, partition_id, instrument_id, symbol,
                            opening_ltp, tick_size_units, price_multiplier)
                       VALUES (%s, %s, %s, %s, %s, %s, %s)
                       ON CONFLICT (trading_date, partition_id, instrument_id)
                       DO UPDATE SET opening_ltp = EXCLUDED.opening_ltp,
                                     tick_size_units = EXCLUDED.tick_size_units,
                                     price_multiplier = EXCLUDED.price_multiplier""",
                    rows["contracts"],
                )
            if offset == 0 or opened is not None or closed is not None:
                self.reference.execute(
                    """INSERT INTO sessions VALUES (%s, %s, %s, %s)
                       ON CONFLICT (trading_date, partition_id) DO UPDATE SET
                       opened_ns = COALESCE(sessions.opened_ns, EXCLUDED.opened_ns),
                       closed_ns = COALESCE(sessions.closed_ns, EXCLUDED.closed_ns)""",
                    (*session, opened, closed),
                )
            self.reference.execute(
                """INSERT INTO journal_checkpoints VALUES (%s, %s, %s)
                   ON CONFLICT (trading_date, partition_id) DO UPDATE
                   SET record_count = EXCLUDED.record_count""",
                (*session, offset + count),
            )
            return count

    def _write_downstream(self, rows, session):
        backoffice = self.writers.submit(self._write_backoffice, rows, session)
        marketdata = self.writers.submit(self._write_marketdata, rows, session)
        # Let both transactions settle before releasing the reference lock,
        # even when either future has already failed.
        wait((backoffice, marketdata))
        backoffice.result()
        marketdata.result()

    def _write_backoffice(self, rows, session):
        with self.backoffice.transaction():
            insert(self.backoffice, "participants", rows.get("participants"))
            self.tables["order_events"].write(rows.get("order_events"), session)
            self.tables["executions"].write(rows.get("executions"), session)

    def _write_marketdata(self, rows, session):
        with self.marketdata.transaction():
            self.tables["trades"].write(rows.get("trades"), session)
            self.tables["quotes"].write(rows.get("quotes"), session)

    def _decode(self, records, path, session, offset):
        rows = defaultdict(list)
        opened = closed = None
        for ordinal, (kind, *fields) in enumerate(RECORD.iter_unpack(records), offset + 1):
            if kind == 1:
                opened = fields[0]
            elif kind == 2:
                instrument, opening_ltp = fields[:2]
                # Unused fields in older journals were zero.
                multiplier = (
                    format(Decimal(fields[2]).scaleb(-fields[3]), "f") if fields[2] else "1"
                )
                rows["contracts"].append(
                    (
                        *session,
                        instrument,
                        self.native.instrument_symbol(instrument),
                        opening_ltp,
                        fields[4] or 1,
                        multiplier,
                    )
                )
            elif kind == 3:
                rows["order_events"].append((ordinal, *fields[:18]))
            elif kind == 4:
                trade = fields[:5]
                rows["trades"].append((ordinal, *trade))
                rows["executions"].extend(
                    [
                        (ordinal, 1, *trade, fields[5], fields[7], fields[9]),
                        (ordinal, 2, *trade, fields[6], fields[8], fields[9]),
                    ]
                )
            elif kind == 5:
                rows["quotes"].append((ordinal, *fields[:7]))
            elif kind == 6:
                closed = fields[0]
            elif kind == 7:
                rows["participants"].append((*session, fields[0]))
            else:
                raise ValueError(f"Invalid SIMX journal record {ordinal} in {path}")
        return rows, opened, closed


def scan(ingester: Ingester, runtime: Path) -> int:
    """Ingest available records and remember unchanged exhausted journal files."""
    count = 0
    settled = {}
    quiet_before = time_ns() - QUIET_NS
    for path in sorted(runtime.glob("*/*.journal")):
        if not (path.parent.name.isdecimal() and path.stem.isdecimal() and len(path.stem) == 8):
            continue
        try:
            stats = path.stat()
            extent = (stats.st_dev, stats.st_ino, stats.st_size, stats.st_mtime_ns)
            if ingester.settled_journals.get(path) == extent:
                settled[path] = extent
                continue
            # Leave the batch size unchanged while the worker is actively trading.
            limit = BACKLOG_BATCH if stats.st_mtime_ns <= quiet_before else BATCH
            ingested = ingester.ingest(
                path, date.fromisoformat(path.stem), int(path.parent.name), limit
            )
        except FileNotFoundError:
            continue
        if ingested is not None:
            count += ingested
            if ingested < limit:
                # A concurrent append changes the extent and is read next time.
                settled[path] = extent
    ingester.settled_journals = settled
    return count


def run(dsn: str, config: Config, native: NativeSnapshots, stop: Event, once: bool):
    """Publish routing and poll for journals, reconnecting after database outages."""
    schema = history_schema(config.runtime_dir)
    while not stop.is_set():
        try:
            with ExitStack() as stack:
                connections = [stack.enter_context(connect(dsn, name, schema)) for name in SCHEMAS]
                writers = stack.enter_context(ThreadPoolExecutor(max_workers=2))
                ingester = Ingester(connections, native, schema, writers=writers)
                publish_config(ingester.reference, config)
                while not stop.is_set():
                    if scan(ingester, config.runtime_dir) == 0:
                        if once:
                            return
                        stop.wait(IDLE_POLL_SECONDS)
        except psycopg.OperationalError:
            if once:
                raise
            logging.warning("PostgreSQL unavailable. Retrying history ingestion.")
            stop.wait(1)


def main():
    """Initialize history or run one-shot or continuous ingestion."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("config", type=Path, nargs="?")
    parser.add_argument(
        "--init", action="store_true", help="initialize tables in the three provisioned databases"
    )
    parser.add_argument("--once", action="store_true", help="ingest available records and exit")
    args = parser.parse_args()
    dsn = os.environ["SIMX_HISTORY_DSN"]
    if args.config is None:
        if args.init:
            init_tables(dsn)
            return
        parser.error("the partition config is required unless --init is specified")
    stop = Event()
    signal.signal(signal.SIGTERM, lambda *_: stop.set())
    signal.signal(signal.SIGINT, lambda *_: stop.set())
    binaries = bin_path()
    native = NativeSnapshots(binaries)
    config = load_config(args.config, native, binaries)
    if args.init:
        init_tables(dsn, history_schema(config.runtime_dir))
    else:
        run(dsn, config, native, stop, args.once)


if __name__ == "__main__":
    main()
