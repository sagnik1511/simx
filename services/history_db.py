"""PostgreSQL connections and runtime namespaces for SIMX history."""

from hashlib import blake2b
import os
from pathlib import Path

import psycopg
from psycopg.rows import dict_row

REFDATA = "simx_refdata"
BACKOFFICE = "simx_backoffice"
MARKETDATA = "simx_marketdata"


def history_schema(runtime: Path) -> str:
    """Select one history namespace for the canonical runtime directory."""
    digest = blake2b(os.fsencode(runtime.resolve()), digest_size=16).hexdigest()
    return f"simx_{digest}"


def connect(dsn: str, database: str, schema: str = "public"):
    """Open an autocommit connection scoped to the requested history schema."""
    return psycopg.connect(
        dsn,
        dbname=database,
        autocommit=True,
        connect_timeout=3,
        row_factory=dict_row,
        options=f"-csearch_path={schema}",
    )
