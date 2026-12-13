"""Tabular, date-scoped historical queries for the FastAPI service."""

from datetime import date
import os

from fastapi import Depends, HTTPException, Query, Response
import psycopg
from typing_extensions import TypedDict

from .history_db import BACKOFFICE, MARKETDATA, REFDATA, connect

CONTRACT_ROWS = """
SELECT trading_date, partition_id, instrument_id, symbol, opening_ltp,
       tick_size_units AS tick_size, price_multiplier
FROM contracts WHERE trading_date=%s
"""


class PublicHistoryRow(TypedDict):
    """Shared keys and timestamps for public journal records."""

    trading_date: date
    partition_id: int
    journal_seq: int
    event_ns: int
    instrument_id: int


class TradeHistoryRow(PublicHistoryRow):
    """A public execution exposed through the trade endpoint."""

    trade_id: int
    price_ticks: int
    quantity: int


class QuoteHistoryRow(PublicHistoryRow):
    """A sequenced top-of-book update exposed through the quote endpoint."""

    feed_sequence: int
    bid_price_ticks: int
    bid_quantity: int
    ask_price_ticks: int
    ask_quantity: int


def fetch(database, statement, parameters, schema):
    """Query runtime history and translate unavailable storage into HTTP 503."""
    dsn = os.environ.get("SIMX_HISTORY_DSN")
    if not dsn:
        raise HTTPException(503, "PostgreSQL history is not configured")
    try:
        with connect(dsn, database, schema) as connection:
            return connection.execute(statement, parameters).fetchall()
    except (psycopg.OperationalError, psycopg.errors.UndefinedTable) as error:
        raise HTTPException(503, "PostgreSQL history is unavailable") from error


def attach_history(app, authorized_participant, read_history):
    """Register public history and authenticated account history routes."""

    @app.get("/v1/history/sessions")
    def historical_sessions(trading_date: date):
        return read_history(
            REFDATA,
            "SELECT * FROM sessions WHERE trading_date=%s ORDER BY partition_id",
            (trading_date,),
        )

    @app.get("/v1/history/contracts")
    def historical_contracts(trading_date: date):
        return read_history(
            REFDATA,
            CONTRACT_ROWS + " ORDER BY partition_id, instrument_id",
            (trading_date,),
        )

    def contract_filter(symbol, trading_date):
        rows = read_history(
            REFDATA,
            CONTRACT_ROWS + " AND symbol=%s",
            (trading_date, symbol.upper()),
        )
        if not rows:
            raise HTTPException(404, "No archived contract for that date")
        return rows[0]

    @app.get("/v1/history/contracts/{symbol}")
    def historical_contract(symbol: str, trading_date: date):
        contract = contract_filter(symbol, trading_date)
        rows = read_history(
            MARKETDATA,
            """SELECT ltp, traded_quantity, ttv, last_trade_ns FROM contract_totals
               WHERE trading_date=%s AND partition_id=%s AND instrument_id=%s""",
            (trading_date, contract["partition_id"], contract["instrument_id"]),
        )
        totals = (
            rows[0]
            if rows
            else {
                "ltp": contract["opening_ltp"],
                "traded_quantity": 0,
                "ttv": 0,
                "last_trade_ns": None,
            }
        )
        return {**contract, **totals}

    @app.get("/v1/history/trades")
    def historical_trades(
        symbol: str,
        trading_date: date,
        after_seq: int = Query(0, ge=0),
        limit: int = Query(100, ge=1, le=1000),
    ) -> list[TradeHistoryRow]:
        contract = contract_filter(symbol, trading_date)
        return read_history(
            MARKETDATA,
            """SELECT * FROM trades WHERE trading_date=%s AND partition_id=%s AND instrument_id=%s
                                AND journal_seq>%s ORDER BY journal_seq LIMIT %s""",
            (trading_date, contract["partition_id"], contract["instrument_id"], after_seq, limit),
        )

    @app.get("/v1/history/quotes")
    def historical_quotes(
        symbol: str,
        trading_date: date,
        after_seq: int = Query(0, ge=0),
        limit: int = Query(100, ge=1, le=1000),
    ) -> list[QuoteHistoryRow]:
        contract = contract_filter(symbol, trading_date)
        return read_history(
            MARKETDATA,
            """SELECT * FROM quotes WHERE trading_date=%s AND partition_id=%s AND instrument_id=%s
                                AND journal_seq>%s ORDER BY journal_seq LIMIT %s""",
            (trading_date, contract["partition_id"], contract["instrument_id"], after_seq, limit),
        )

    @app.get("/v1/history/accounts/me/orders")
    def historical_orders(
        trading_date: date,
        response: Response,
        limit: int = Query(100, ge=1, le=1000),
        offset: int = Query(0, ge=0),
        participant: int = Depends(authorized_participant),
    ):
        response.headers["Cache-Control"] = "no-store"
        return read_history(
            BACKOFFICE,
            """SELECT * FROM order_events WHERE trading_date=%s AND participant_id=%s
                      ORDER BY partition_id, journal_seq LIMIT %s OFFSET %s""",
            (trading_date, participant, limit, offset),
        )

    @app.get("/v1/history/accounts/me/executions")
    def historical_executions(
        trading_date: date,
        response: Response,
        limit: int = Query(100, ge=1, le=1000),
        offset: int = Query(0, ge=0),
        participant: int = Depends(authorized_participant),
    ):
        response.headers["Cache-Control"] = "no-store"
        return read_history(
            BACKOFFICE,
            """SELECT * FROM executions WHERE trading_date=%s AND participant_id=%s
                      ORDER BY partition_id, journal_seq, side LIMIT %s OFFSET %s""",
            (trading_date, participant, limit, offset),
        )

    @app.get("/v1/history/accounts/me/positions")
    def historical_positions(
        trading_date: date, response: Response, participant: int = Depends(authorized_participant)
    ):
        response.headers["Cache-Control"] = "no-store"
        return read_history(
            BACKOFFICE,
            """SELECT trading_date, partition_id, instrument_id,
                      SUM(CASE WHEN side=1 THEN quantity ELSE 0 END) AS bought_quantity,
                      SUM(CASE WHEN side=2 THEN quantity ELSE 0 END) AS sold_quantity,
                      SUM(CASE WHEN side=1 THEN quantity ELSE -quantity END) AS net_quantity
               FROM executions WHERE trading_date=%s AND participant_id=%s
               GROUP BY trading_date, partition_id, instrument_id
               ORDER BY partition_id, instrument_id""",
            (trading_date, participant),
        )
