"""Shared setup and measurement helpers for local benchmarks."""

from contextlib import ExitStack, contextmanager
from http.client import HTTPConnection
import json
import os
from pathlib import Path
import select
import socket
import subprocess
import sys
from time import monotonic, sleep


ROOT = Path(__file__).resolve().parents[1]


def token(participant):
    """Return the hexadecimal token used by the native benchmark client."""
    return (bytes([participant]) + bytes(30) + bytes([119])).hex()


def _private_file(path, flags):
    return os.open(path, flags, 0o600)


def write_credentials(path, participants):
    """Create a private credential file for an isolated simulation."""
    with open(path, "x", encoding="ascii", opener=_private_file) as output:
        for participant in participants:
            output.write(f"{participant} {token(participant)}\n")


def rest_command(port):
    """Return the loopback REST command for a benchmark partition setup."""
    return [
        sys.executable,
        "-m",
        "uvicorn",
        "services.rest:create_app",
        "--factory",
        "--port",
        str(port),
        "--log-level",
        "warning",
        "--no-access-log",
    ]


@contextmanager
def _managed_subprocess(command, **options):
    with subprocess.Popen(command, **options) as process:
        try:
            yield process
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()


def managed_process(cleanup, command, *, cwd, env, stdin=None):
    """Register a subprocess with the trial's teardown stack."""
    return cleanup.enter_context(
        _managed_subprocess(
            command,
            cwd=cwd,
            env=env,
            stdin=stdin,
            stdout=subprocess.PIPE,
            bufsize=0,
        )
    )


def launch_postgres(work):
    """Start the trial's PostgreSQL server on its disposable Unix socket."""
    subprocess.run(
        [
            "pg_ctl",
            "-D",
            work / "pg",
            "-l",
            work / "postgres.log",
            "-o",
            f"-k {work} -c listen_addresses=''",
            "-w",
            "start",
        ],
        check=True,
        stdout=subprocess.DEVNULL,
    )


def ready(process, prefix):
    """Wait for one expected message on a service's startup pipe."""
    readable, _, _ = select.select([process.stdout], [], [], 10)
    if not readable:
        raise RuntimeError(f"{process.args[0]} startup timed out")
    line = process.stdout.readline()
    if not line.startswith(prefix):
        raise RuntimeError(f"Unexpected startup from {process.args[0]}: {line!r}")
    return line


def available_ports(count):
    """Reserve distinct loopback ports long enough to discover their numbers."""
    with ExitStack() as sockets:
        ports = []
        for _ in range(count):
            reservation = sockets.enter_context(socket.socket())
            reservation.bind(("127.0.0.1", 0))
            ports.append(reservation.getsockname()[1])
        return ports


def wait_for(check, message, timeout=20):
    """Poll a readiness condition until it succeeds or the deadline expires."""
    deadline = monotonic() + timeout
    while monotonic() < deadline:
        if check():
            return
        sleep(0.025)
    raise RuntimeError(message)


def start_postgres(work, env, cleanup, config=None):
    """Provision disposable history databases on a private Unix socket."""
    cluster = work / "pg"
    subprocess.run(
        ["initdb", "-D", cluster, "-A", "trust", "--no-locale", "--encoding=UTF8"],
        check=True,
        stdout=subprocess.DEVNULL,
    )
    launch_postgres(work)
    cleanup.callback(
        subprocess.run,
        ["pg_ctl", "-D", cluster, "-m", "fast", "-w", "stop"],
        check=True,
        stdout=subprocess.DEVNULL,
    )
    for name in ("simx_refdata", "simx_backoffice", "simx_marketdata"):
        subprocess.run(["createdb", "--host", work, name], check=True)
    env["SIMX_HISTORY_DSN"] = f"host={work} dbname=postgres"
    command = [sys.executable, "-m", "services.history", "--init"]
    if config is not None:
        command.append(str(config))
    subprocess.run(command, cwd=ROOT, env=env, check=True)


def rest_ready(port, partitions):
    """Check that REST reports the expected number of open contracts."""
    connection = HTTPConnection("127.0.0.1", port, timeout=2)
    try:
        connection.request("GET", "/v1/contracts")
        response = connection.getresponse()
        payload = response.read()
        return (
            response.status == 200
            and sum(row["session_state"] == "open" for row in json.loads(payload)) == partitions
        )
    except OSError:
        return False
    finally:
        connection.close()


def percentile(values, percent):
    """Select the requested percentile using the benchmark's lower-rank convention."""
    return sorted(values)[(len(values) - 1) * percent // 100]
