"""Process and credential helpers for the local benchmark drivers."""

from contextlib import contextmanager
import os
import subprocess
import sys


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
