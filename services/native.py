"""Read C++ partition snapshots through their C interface."""

import ctypes as c
import os
from pathlib import Path


class SnapshotUnavailable(RuntimeError):
    """The requested native snapshot cannot be read consistently."""


class NativeSnapshots:
    """Bind the reference library and expose native lookup and snapshot calls."""

    def __init__(self, bin_dir: Path):
        self.library = c.CDLL(str(bin_dir / "libsimx_reference.so"))
        self.library.simx_instrument_id.argtypes = [c.c_char_p]
        self.library.simx_instrument_id.restype = c.c_int
        self.library.simx_instrument_symbol.argtypes = [c.c_uint]
        self.library.simx_instrument_symbol.restype = c.c_char_p
        self.library.simx_instrument_count.argtypes = []
        self.library.simx_instrument_count.restype = c.c_uint
        self.library.simx_read_partition.argtypes = [
            c.c_char_p,
            c.c_uint,
            c.c_uint,
            c.POINTER(c.c_uint64),
            c.POINTER(c.c_uint64),
        ]
        self.library.simx_read_partition.restype = c.c_int
        self.row_type = c.c_uint64 * 6
        self.table_type = self.row_type * self.library.simx_instrument_count()

    def instrument_id(self, symbol: str) -> int:
        """Look up the numeric ID for an instrument symbol."""
        return self.library.simx_instrument_id(symbol.encode("ascii"))

    def instrument_symbol(self, instrument: int) -> str:
        """Look up the symbol or reject an unknown instrument ID."""
        symbol = self.library.simx_instrument_symbol(instrument)
        if symbol is None:
            raise ValueError(f"Unknown instrument ID {instrument}")
        return symbol.decode("ascii")

    def read(self, path: Path, date: str, participant: int = 0):
        """Return the native session state and all requested snapshot rows."""
        table = self.table_type()
        state = c.c_uint64()
        result = self.library.simx_read_partition(
            os.fsencode(path),
            int(date),
            participant,
            c.cast(table, c.POINTER(c.c_uint64)),
            c.byref(state),
        )
        if result:
            labels = {1: "unavailable", 2: "busy", 3: "account configuration mismatch"}
            raise SnapshotUnavailable(labels[result])
        return {1: "open", 2: "closed", 3: "stale"}[state.value], table
