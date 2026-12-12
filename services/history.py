"""Replay native SIMX partition journals into three PostgreSQL databases."""

import argparse
from collections import defaultdict
from contextlib import ExitStack
from datetime import date
import logging
import os
from pathlib import Path
import signal
from struct import Struct
from threading import Event

import psycopg
from psycopg import sql
from psycopg.rows import dict_row

from .config import Config, bin_path, load_config
from .native import NativeSnapshots

REFDATA = "simx_refdata"
BACKOFFICE = "simx_backoffice"
MARKETDATA = "simx_marketdata"
SCHEMAS = {REFDATA: "refdata", BACKOFFICE: "backoffice", MARKETDATA: "marketdata"}
HEADER = Struct("=Q")
RECORD = Struct("=20Q")
FORMAT = 0x53494D584A000001
BATCH = 2048

BASE = "trading_date partition_id"
KEY = f"{BASE} journal_seq"
COLUMNS = {
    "contracts": f"{BASE} instrument_id symbol opening_ltp",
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


def connect(dsn: str, database: str):
    return psycopg.connect(dsn, dbname=database, autocommit=True, connect_timeout=3, row_factory=dict_row)


def init_tables(dsn: str):
    for database, schema in SCHEMAS.items():
        with connect(dsn, database) as connection, connection.transaction():
            connection.execute((Path(__file__).parent / "sql" / f"{schema}.sql").read_text())


def insert(connection, table, rows):
    if not rows:
        return
    columns = COLUMNS[table].split()
    command = sql.SQL("INSERT INTO {} ({}) VALUES ({}) ON CONFLICT DO NOTHING").format(
        sql.Identifier(table), sql.SQL(", ").join(map(sql.Identifier, columns)),
        sql.SQL(", ").join(sql.Placeholder() for _ in columns),
    )
    with connection.cursor() as cursor:
        cursor.executemany(command, rows)


class BatchTable:
    """Keep typed, index-free staging on the writer connection."""

    def __init__(self, connection, table, apply_sql=None):
        columns = sql.SQL(", ").join(map(sql.Identifier, COLUMNS[table].split()))
        destination = sql.Identifier(table)
        name = "ingest_" + table
        stage = sql.Identifier("pg_temp", name)
        connection.execute(sql.SQL("CREATE TEMP TABLE {} (LIKE {}) ON COMMIT DELETE ROWS").format(
            sql.Identifier(name), destination,
        ))
        self.connection = connection
        self.copy = sql.SQL("COPY {} ({}) FROM STDIN").format(stage, columns)
        insert_rows = sql.SQL("INSERT INTO {} ({}) SELECT {} FROM {} ON CONFLICT DO NOTHING").format(
            destination, columns, columns, stage,
        )
        self.apply = (sql.SQL("WITH inserted AS ({} RETURNING *) ").format(insert_rows) + apply_sql
                      if apply_sql is not None else insert_rows)

    def write(self, rows):
        if not rows:
            return
        with self.connection.cursor() as cursor:
            with cursor.copy(self.copy) as copy:
                for row in rows:
                    copy.write_row(row)
            cursor.execute(self.apply)


def publish_config(connection, config: Config):
    day = date.fromisoformat(config.trading_date)
    partitions = {(p.partition_id, p.order_port, p.feed_port) for p in config.partitions}
    contracts = {(p.partition_id, c.instrument_id, c.symbol) for p in config.partitions for c in p.contracts}
    with connection.transaction(), connection.cursor() as cursor:
        cursor.executemany(
            "INSERT INTO partitions VALUES (%s, %s, %s, %s) ON CONFLICT DO NOTHING",
            [(day, *row) for row in partitions],
        )
        insert(connection, "contracts", [(day, *row, None) for row in contracts])
        stored_partitions = connection.execute(
            "SELECT partition_id, order_port, feed_port FROM partitions WHERE trading_date=%s", (day,),
        ).fetchall()
        stored_contracts = connection.execute(
            "SELECT partition_id, instrument_id, symbol FROM contracts WHERE trading_date=%s", (day,),
        ).fetchall()
        if (partitions != {tuple(row.values()) for row in stored_partitions} or
                contracts != {tuple(row.values()) for row in stored_contracts}):
            raise ValueError("The stored partition routing for this trading date differs from the configuration")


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


class Ingester:
    def __init__(self, connections, native: NativeSnapshots):
        self.reference, self.backoffice, self.marketdata = connections
        self.native = native
        self.orders = BatchTable(self.backoffice, "order_events")
        self.executions = BatchTable(self.backoffice, "executions", POSITIONS)
        self.trades = BatchTable(self.marketdata, "trades", TRADE_TOTALS)
        self.quotes = BatchTable(self.marketdata, "quotes")

    def ingest(self, path: Path, trading_date: date, partition_id: int) -> int:
        session = (trading_date, partition_id)
        with self.reference.transaction():
            lock = self.reference.execute(
                "SELECT pg_try_advisory_xact_lock(hashtextextended(%s, 0)) AS acquired",
                (f"simx:{trading_date}:{partition_id}",),
            ).fetchone()
            if not lock["acquired"]:
                return 0
            checkpoint = self.reference.execute(
                "SELECT record_count FROM journal_checkpoints WHERE trading_date=%s AND partition_id=%s",
                session,
            ).fetchone()
            offset = checkpoint["record_count"] if checkpoint else 0
            with path.open("rb") as journal:
                signature = journal.read(HEADER.size)
                if len(signature) < HEADER.size:
                    return 0
                if HEADER.unpack(signature)[0] != FORMAT:
                    raise ValueError(f"Unrecognized SIMX journal format in {path}")
                journal.seek(offset * RECORD.size, os.SEEK_CUR)
                data = journal.read(BATCH * RECORD.size)
            count = len(data) // RECORD.size
            if not count:
                return 0

            rows = defaultdict(list)
            opened = closed = None
            for ordinal, (kind, *fields) in enumerate(
                RECORD.iter_unpack(memoryview(data)[:count * RECORD.size]), offset + 1
            ):
                event = (*session, ordinal)
                if kind == 1:
                    opened = fields[0]
                elif kind == 2:
                    instrument, opening_ltp = fields[:2]
                    rows["contracts"].append((*session, instrument, self.native.instrument_symbol(instrument), opening_ltp))
                elif kind == 3:
                    rows["order_events"].append((*event, *fields[:18]))
                elif kind == 4:
                    trade = fields[:5]
                    buyer, seller, buy_order, sell_order, ingress_sequence = fields[5:10]
                    rows["trades"].append((*event, *trade))
                    rows["executions"].extend([
                        (*event, 1, *trade, buyer, buy_order, ingress_sequence),
                        (*event, 2, *trade, seller, sell_order, ingress_sequence),
                    ])
                elif kind == 5:
                    rows["quotes"].append((*event, *fields[:7]))
                elif kind == 6:
                    closed = fields[0]
                elif kind == 7:
                    rows["participants"].append((*session, fields[0]))
                else:
                    raise ValueError(f"Invalid SIMX journal record {ordinal} in {path}")

            with self.backoffice.transaction():
                insert(self.backoffice, "participants", rows["participants"])
                self.orders.write(rows["order_events"])
                self.executions.write(rows["executions"])
            with self.marketdata.transaction():
                self.trades.write(rows["trades"])
                self.quotes.write(rows["quotes"])
            with self.reference.cursor() as cursor:
                cursor.executemany(
                    """INSERT INTO contracts VALUES (%s, %s, %s, %s, %s)
                       ON CONFLICT (trading_date, partition_id, instrument_id)
                       DO UPDATE SET opening_ltp = EXCLUDED.opening_ltp""",
                    rows["contracts"],
                )
            self.reference.execute(
                """INSERT INTO sessions VALUES (%s, %s, %s, %s)
                   ON CONFLICT (trading_date, partition_id) DO UPDATE SET
                   opened_ns = COALESCE(sessions.opened_ns, EXCLUDED.opened_ns),
                   closed_ns = COALESCE(sessions.closed_ns, EXCLUDED.closed_ns)""",
                (*session, opened, closed),
            )
            self.reference.execute(
                """INSERT INTO journal_checkpoints VALUES (%s, %s, %s)
                   ON CONFLICT (trading_date, partition_id) DO UPDATE SET record_count = EXCLUDED.record_count""",
                (*session, offset + count),
            )
            return count


def scan(ingester: Ingester, runtime: Path) -> int:
    count = 0
    for path in sorted(runtime.glob("*/*.journal")):
        if path.parent.name.isdecimal() and path.stem.isdecimal() and len(path.stem) == 8:
            count += ingester.ingest(path, date.fromisoformat(path.stem), int(path.parent.name))
    return count


def run(dsn: str, config: Config, native: NativeSnapshots, stop: Event, once: bool):
    while not stop.is_set():
        try:
            with ExitStack() as stack:
                ingester = Ingester(
                    [stack.enter_context(connect(dsn, name)) for name in SCHEMAS], native,
                )
                publish_config(ingester.reference, config)
                while not stop.is_set():
                    if scan(ingester, config.runtime_dir) == 0:
                        if once:
                            return
                        stop.wait(0.1)
        except psycopg.OperationalError:
            if once:
                raise
            logging.warning("PostgreSQL unavailable. Retrying history ingestion.")
            stop.wait(1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("config", type=Path, nargs="?")
    parser.add_argument("--init", action="store_true", help="initialize tables in the three provisioned databases")
    parser.add_argument("--once", action="store_true", help="ingest available records and exit")
    args = parser.parse_args()
    dsn = os.environ["SIMX_HISTORY_DSN"]
    if args.init:
        init_tables(dsn)
        return
    if args.config is None:
        parser.error("the partition config is required unless --init is specified")
    stop = Event()
    signal.signal(signal.SIGTERM, lambda *_: stop.set())
    signal.signal(signal.SIGINT, lambda *_: stop.set())
    binaries = bin_path()
    native = NativeSnapshots(binaries)
    config = load_config(args.config, native, binaries)
    run(dsn, config, native, stop, args.once)


if __name__ == "__main__":
    main()
