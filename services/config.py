"""Shared REST and process-launch configuration."""

from dataclasses import dataclass
from datetime import datetime
import json
import os
from pathlib import Path
import re
import stat

from .native import NativeSnapshots


@dataclass(frozen=True)
class Contract:
    """An instrument assigned to a partition."""

    symbol: str
    instrument_id: int


@dataclass(frozen=True)
class Partition:
    """The ports, instruments, and runtime directory for one worker."""

    partition_id: int
    order_port: int
    feed_port: int
    contracts: tuple[Contract, ...]
    directory: Path

    def snapshot(self, trading_date: str) -> Path:
        """Return the native snapshot path for a trading date."""
        return self.directory / f"{trading_date}.snapshot"


@dataclass(frozen=True)
class Config:
    """Validated inputs shared by the launcher, REST service, and ingester."""

    trading_date: str
    credentials_file: Path
    partitions: tuple[Partition, ...]
    bin_dir: Path
    runtime_dir: Path


def _load_contracts(symbols, native, used_symbols):
    contracts = []
    for symbol in symbols:
        if not isinstance(symbol, str) or not re.fullmatch(r"[A-Z]+", symbol):
            raise ValueError(f"Invalid contract symbol {symbol!r}")
        instrument = native.instrument_id(symbol)
        if instrument < 0 or symbol in used_symbols:
            raise ValueError(f"Unknown or duplicate contract symbol {symbol}")
        used_symbols.add(symbol)
        contracts.append(Contract(symbol, instrument))
    if not contracts:
        raise ValueError("Each partition requires at least one contract")
    return tuple(contracts)


def load_config(path: Path, native: NativeSnapshots, bin_dir: Path) -> Config:
    """Resolve configuration paths and validate unique routing assignments."""
    path = path.resolve()
    data = json.loads(path.read_text())
    date = data["trading_date"]
    if not isinstance(date, str) or not re.fullmatch(r"[0-9]{8}", date):
        raise ValueError("Trading date must use YYYYMMDD")
    datetime.strptime(date, "%Y%m%d")
    runtime_dir = (path.parent / data["runtime_dir"]).resolve()
    credentials = (path.parent / data["credentials_file"]).resolve()
    partitions = []
    used_ports = set()
    used_ids = set()
    used_symbols = set()
    for entry in data["partitions"]:
        partition_id = entry["partition_id"]
        if (
            not isinstance(partition_id, int)
            or isinstance(partition_id, bool)
            or not 0 <= partition_id < 2**63
            or partition_id in used_ids
        ):
            raise ValueError("Partition IDs must be distinct nonnegative integers")
        used_ids.add(partition_id)
        ports = entry["order_port"], entry["feed_port"]
        for port in ports:
            if (
                not isinstance(port, int)
                or isinstance(port, bool)
                or not 1 <= port <= 65535
                or port in used_ports
            ):
                raise ValueError("Partition ports must be distinct integers in 1..65535")
            used_ports.add(port)
        partitions.append(
            Partition(
                partition_id,
                *ports,
                _load_contracts(entry["symbols"], native, used_symbols),
                runtime_dir / str(partition_id),
            )
        )
    if not partitions:
        raise ValueError("Configure at least one partition")
    return Config(date, credentials, tuple(partitions), bin_dir, runtime_dir)


def load_credentials(path: Path) -> dict[int, bytes]:
    """Read owner-only participant credentials and validate tokens."""
    flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK
    with os.fdopen(os.open(path, flags), "r", encoding="ascii") as source:
        metadata = os.fstat(source.fileno())
        if (
            not stat.S_ISREG(metadata.st_mode)
            or metadata.st_uid != os.geteuid()
            or metadata.st_mode & 0o077
        ):
            raise ValueError("Credentials require an owner-only regular file")
        contents = source.read(256 * 1024 + 1)
    if len(contents) > 256 * 1024:
        raise ValueError("Credential file exceeds the gateway size limit")

    credentials = {}
    tokens = set()
    for line in contents.splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        fields = line.split()
        if (
            len(fields) != 2
            or not re.fullmatch(r"[0-9]{1,10}", fields[0])
            or not re.fullmatch(r"[a-fA-F0-9]{64}", fields[1])
        ):
            raise ValueError("Expected a participant ID and a 32-byte hex token")
        participant = int(fields[0])
        token = bytes.fromhex(fields[1])
        if (
            not 0 < participant < 2**32
            or participant in credentials
            or not any(token)
            or token in tokens
        ):
            raise ValueError("Participant IDs and nonzero tokens must be unique")
        credentials[participant] = token
        tokens.add(token)
    if not 1 <= len(credentials) <= 4096:
        raise ValueError("Configure 1 through 4096 participants")
    return credentials


def bin_path() -> Path:
    """Resolve the native binary directory for the current environment."""
    return Path(os.environ.get("SIMX_BIN_DIR", "bin")).resolve()
