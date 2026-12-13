"""PostgreSQL-backed SIMX reference, account and history queries."""

from contextlib import asynccontextmanager
from datetime import date
from hmac import compare_digest
import os
from pathlib import Path
import re

from fastapi import Depends, FastAPI, HTTPException, Request, Response
from fastapi.security import HTTPAuthorizationCredentials, HTTPBearer

from .config import bin_path, load_config, load_credentials
from .history_db import BACKOFFICE, MARKETDATA, REFDATA, history_schema
from .history_rest import attach_history, fetch
from .native import NativeSnapshots

bearer = HTTPBearer(auto_error=False)

SESSION_STATE = """
CASE WHEN s.closed_ns IS NOT NULL THEN 'closed'
     WHEN s.opened_ns IS NOT NULL THEN 'open'
     ELSE 'unavailable' END AS session_state
"""
CONTRACT_ROWS = f"""
SELECT c.symbol, c.instrument_id, c.partition_id, c.opening_ltp, c.tick_size_units AS tick_size,
       c.price_multiplier, p.order_port,
       p.feed_port, {SESSION_STATE}
FROM contracts c
JOIN partitions p USING (trading_date, partition_id)
LEFT JOIN sessions s USING (trading_date, partition_id)
WHERE c.trading_date=%s
"""


def create_app(config_path: Path | None = None, bin_dir: Path | None = None) -> FastAPI:
    """Create the REST app and load runtime routing during application startup."""

    @asynccontextmanager
    async def lifespan(app: FastAPI):
        binaries = bin_dir or bin_path()
        path = config_path or Path(os.environ["SIMX_CONFIG"])
        config = load_config(path, NativeSnapshots(binaries), binaries)
        app.state.trading_date = date.fromisoformat(config.trading_date)
        app.state.history_schema = history_schema(config.runtime_dir)
        app.state.credentials = load_credentials(config.credentials_file)
        yield

    app = FastAPI(title="SIMX reference and accounts", version="1", lifespan=lifespan)

    def read_history(database, statement, parameters):
        return fetch(database, statement, parameters, app.state.history_schema)

    def authorized_participant(
        request: Request,
        authorization: HTTPAuthorizationCredentials | None = Depends(bearer),
    ) -> int:
        participant = None
        if authorization and re.fullmatch(r"[a-fA-F0-9]{64}", authorization.credentials):
            token = bytes.fromhex(authorization.credentials)
            for candidate, expected in request.app.state.credentials.items():
                if compare_digest(token, expected):
                    participant = candidate
        if participant is None:
            raise HTTPException(
                401,
                "Valid participant bearer token required",
                headers={"WWW-Authenticate": "Bearer"},
            )
        return participant

    def contracts_for_day(day: date, symbol: str | None = None):
        statement, parameters = CONTRACT_ROWS, (day,)
        if symbol is not None:
            statement += " AND c.symbol=%s"
            parameters += (symbol.upper(),)
        rows = read_history(
            REFDATA, statement + " ORDER BY c.partition_id, c.instrument_id", parameters
        )
        if not rows:
            return []

        if symbol is None:
            totals = read_history(
                MARKETDATA, "SELECT * FROM contract_totals WHERE trading_date=%s", (day,)
            )
        else:
            row = rows[0]
            totals = read_history(
                MARKETDATA,
                """SELECT * FROM contract_totals
                           WHERE trading_date=%s AND partition_id=%s AND instrument_id=%s""",
                (day, row["partition_id"], row["instrument_id"]),
            )
        by_contract = {(row["partition_id"], row["instrument_id"]): row for row in totals}
        entries = []
        for row in rows:
            routing = {key: row[key] for key in ("partition_id", "order_port", "feed_port")}
            opened = row["session_state"] != "unavailable"
            stats = by_contract.get((row["partition_id"], row["instrument_id"]), {})
            entries.append(
                {
                    "symbol": row["symbol"],
                    "instrument_id": row["instrument_id"],
                    **routing,
                    "partition": routing,
                    "trading_date": day.strftime("%Y%m%d"),
                    "session_state": row["session_state"],
                    "tick_size": row["tick_size"],
                    "price_multiplier": row["price_multiplier"],
                    "ltp": stats.get("ltp", row["opening_ltp"]) if opened else None,
                    "traded_quantity": stats.get("traded_quantity", 0) if opened else None,
                    "ttv": stats.get("ttv", 0) if opened else None,
                    "last_trade_ns": stats.get("last_trade_ns") if opened else None,
                    "counters_at_limit": False,
                }
            )
        return entries

    @app.get("/v1/partitions")
    def partitions(request: Request):
        rows = read_history(
            REFDATA,
            """SELECT p.partition_id, p.order_port, p.feed_port,
                      array_agg(c.symbol ORDER BY c.instrument_id) AS symbols
               FROM partitions p JOIN contracts c USING (trading_date, partition_id)
               WHERE p.trading_date=%s GROUP BY p.trading_date, p.partition_id
               ORDER BY p.partition_id""",
            (request.app.state.trading_date,),
        )
        return [
            {**row, "trading_date": request.app.state.trading_date.strftime("%Y%m%d")}
            for row in rows
        ]

    @app.get("/v1/contracts")
    def contracts(request: Request):
        return contracts_for_day(request.app.state.trading_date)

    @app.get("/v1/contracts/{symbol}")
    def contract_details(symbol: str, request: Request):
        rows = contracts_for_day(request.app.state.trading_date, symbol)
        if not rows:
            raise HTTPException(404, "Unknown contract")
        return rows[0]

    @app.get("/v1/accounts/me")
    def my_account(
        request: Request, response: Response, participant: int = Depends(authorized_participant)
    ):
        day = request.app.state.trading_date
        sessions = read_history(
            REFDATA,
            f"""SELECT p.partition_id, {SESSION_STATE} FROM partitions p
                LEFT JOIN sessions s USING (trading_date, partition_id)
                WHERE p.trading_date=%s ORDER BY p.partition_id""",
            (day,),
        )
        if not sessions or any(row["session_state"] == "unavailable" for row in sessions):
            raise HTTPException(503, "Account history unavailable until all partitions open")
        contracts = read_history(
            REFDATA,
            "SELECT partition_id, instrument_id, symbol FROM contracts WHERE trading_date=%s",
            (day,),
        )
        names = {(row["partition_id"], row["instrument_id"]): row["symbol"] for row in contracts}
        positions = read_history(
            BACKOFFICE,
            """SELECT partition_id, instrument_id, bought_quantity, sold_quantity,
                      bought_quantity - sold_quantity AS net_quantity
               FROM positions WHERE trading_date=%s AND participant_id=%s
               ORDER BY partition_id, instrument_id""",
            (day, participant),
        )
        for row in positions:
            row["symbol"] = names[(row["partition_id"], row["instrument_id"])]
            row["counters_at_limit"] = False
        response.headers["Cache-Control"] = "no-store"
        return {
            "participant_id": participant,
            "trading_date": day.strftime("%Y%m%d"),
            "partitions": sessions,
            "positions": positions,
        }

    attach_history(app, authorized_participant, read_history)
    return app
