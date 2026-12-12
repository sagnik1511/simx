"""Launch one matching worker, order gateway, and feed per configured partition."""

import argparse
from collections.abc import Sequence
from pathlib import Path
import select
import signal
import subprocess
import tempfile
import time

from .config import Config, bin_path, load_config, load_credentials
from .native import NativeSnapshots


def start(children: list[subprocess.Popen], args: Sequence[str | Path], ready: str):
    """Start and track a worker, then wait for its readiness message."""
    # The launcher drains workers before closing these handles in wait_until.
    process = subprocess.Popen(args, stdout=subprocess.PIPE, text=True)  # pylint: disable=consider-using-with
    children.append(process)
    assert process.stdout is not None
    readable, _, _ = select.select([process.stdout], [], [], 15)
    output = process.stdout.readline().strip() if readable else ""
    if not output.startswith(ready):
        raise RuntimeError(f"{Path(args[0]).name} did not start: {output or 'no readiness signal'}")
    print(output, flush=True)
    return process


def terminate(processes: list[subprocess.Popen]):
    """Send termination to the children that are still running."""
    for process in processes:
        if process.poll() is None:
            process.terminate()


def wait_until(processes: list[subprocess.Popen], seconds: float):
    """Wait for children within one shared deadline and kill overdue processes."""
    deadline = time.monotonic() + seconds
    for process in processes:
        try:
            process.wait(max(0, deadline - time.monotonic()))
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
        process.stdout.close()


def run(config: Config):
    """Launch each partition in dependency order and drain workers on shutdown."""
    participants = ",".join(map(str, load_credentials(config.credentials_file)))
    for partition in config.partitions:
        partition.directory.mkdir(parents=True, exist_ok=True, mode=0o700)
        snapshot = partition.snapshot(config.trading_date)
        if snapshot.exists():
            raise ValueError(f"Session already exists at {snapshot}")

    workers: list[subprocess.Popen] = []
    orders: list[subprocess.Popen] = []
    feeds: list[subprocess.Popen] = []
    with tempfile.TemporaryDirectory(prefix="simx-partitions-", dir="/tmp") as temp:
        try:
            for index, partition in enumerate(config.partitions):
                prefix = Path(temp) / str(index)
                ingress, egress, market = (
                    prefix.with_suffix(suffix) for suffix in (".in", ".out", ".md")
                )
                symbols = ",".join(str(contract.instrument_id) for contract in partition.contracts)
                start(
                    workers,
                    [
                        config.bin_dir / "matching-gateway",
                        "run-partition",
                        ingress,
                        egress,
                        config.trading_date,
                        partition.directory / "ltp",
                        market,
                        partition.snapshot(config.trading_date),
                        symbols,
                        participants,
                    ],
                    "Matching gateway ready",
                )
                start(
                    feeds,
                    [
                        config.bin_dir / "market-data-distributor",
                        market,
                        str(partition.feed_port),
                        symbols,
                    ],
                    "Market data listening",
                )
                start(
                    orders,
                    [
                        config.bin_dir / "order-transport",
                        "gateway",
                        ingress,
                        str(partition.order_port),
                        config.credentials_file,
                        egress,
                    ],
                    "Listening on",
                )
                print(f"Partition {partition.partition_id} ready", flush=True)

            children = orders + feeds + workers
            while all(process.poll() is None for process in children):
                time.sleep(0.1)
            raise RuntimeError("A partition service exited")
        except KeyboardInterrupt:
            pass
        finally:
            terminate(orders)
            # Closing the gateways releases connected matching workers. Unattached
            # startup workers have no gateway to signal and are killed after the wait.
            wait_until(workers, 5)
            terminate(feeds)
            wait_until(orders + feeds, 5)


def interrupt(_signal, _frame):
    """Route SIGTERM through the same teardown path as Ctrl-C."""
    raise KeyboardInterrupt


def main():
    """Load the partition configuration and run the native services."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("config", type=Path)
    args = parser.parse_args()
    signal.signal(signal.SIGTERM, interrupt)
    binaries = bin_path()
    run(load_config(args.config, NativeSnapshots(binaries), binaries))


if __name__ == "__main__":
    main()
