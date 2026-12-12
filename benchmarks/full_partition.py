"""Run the TCP order gateway, matching worker and public TCP distributor on loopback."""

import argparse
from pathlib import Path
import select
import socket
import subprocess
import tempfile


from benchmark_support import write_credentials


def ready(process, prefix):
    """Wait for one expected message on a service's startup pipe."""
    readable, _, _ = select.select([process.stdout], [], [], 10)
    if not readable:
        raise RuntimeError(f"{process.args[0]} startup timed out")
    line = process.stdout.readline()
    if not line.startswith(prefix):
        raise RuntimeError(f"Unexpected startup from {process.args[0]}: {line!r}")
    return line


# Profilers and exchange processes must share the same startup and teardown scope.
# pylint: disable-next=too-many-locals,too-many-branches,too-many-statements
def run(args, senders, trial):
    """Run and optionally profile one single-partition loopback trial."""
    with tempfile.TemporaryDirectory(prefix="simx-bench-", dir="/tmp") as temporary:
        directory = Path(temporary)
        orders = directory / "orders"
        replies = directory / "replies"
        market = directory / "market"
        credentials = directory / "credentials"
        write_credentials(credentials, range(1, senders + 2))

        with socket.socket() as reserve:
            reserve.bind(("127.0.0.1", 0))
            order_port = reserve.getsockname()[1]

        # The trial stops children and profilers together in its finally block.
        children = []
        profiles = []

        def start(name, *options, stdin=None):
            process = subprocess.Popen(  # pylint: disable=consider-using-with
                [args.bin_dir / name, *map(str, options)],
                bufsize=0,
                stdout=subprocess.PIPE,
                stdin=stdin,
            )
            children.append(process)
            return process

        try:
            worker = start(
                "matching-gateway", "run", orders, replies, "20261212", directory / "ltp", market
            )
            ready(worker, b"Matching gateway ready")
            publisher = start("market-data-distributor", market, 0)
            public_port = int(ready(publisher, b"Market data listening").rsplit(b":", 1)[1])
            gateway = start("order-transport", "gateway", orders, order_port, credentials, replies)
            ready(gateway, b"Listening")
            driver = start(
                "benchmarks/full_partition",
                order_port,
                public_port,
                senders,
                args.orders,
                args.subscribers,
                stdin=subprocess.PIPE,
            )
            ready(driver, b"ready")

            if args.profile_dir:
                for name, process in (
                    ("order-gateway", gateway),
                    ("matching-worker", worker),
                    ("public-distributor", publisher),
                ):
                    path = args.profile_dir / f"{name}.sample.txt"
                    with path.with_suffix(".log").open("wb") as log:
                        sample = subprocess.Popen(  # pylint: disable=consider-using-with
                            [
                                "sample",
                                str(process.pid),
                                str(args.profile_seconds),
                                "1",
                                "-file",
                                str(path),
                            ],
                            stdout=log,
                            stderr=subprocess.STDOUT,
                        )
                    profiles.append(sample)

            summary, _ = driver.communicate(input=b"\n", timeout=args.timeout)
            if driver.returncode:
                raise RuntimeError(f"Benchmark driver failed with exit code {driver.returncode}")

            for sampler in profiles:
                if sampler.wait(timeout=args.profile_seconds + 10):
                    raise RuntimeError(f"Sampling failed. See {args.profile_dir}")
            rows = summary.decode().splitlines()
            if profiles:
                throughput = rows[-1].split(",")
                workload_seconds = int(throughput[1]) / float(throughput[-1])
                if workload_seconds < args.profile_seconds + 0.5:
                    raise RuntimeError(
                        "Order workload was too short for the requested profile duration"
                    )

            for row in rows:
                print(f"{trial},{senders},{args.subscribers},{row}", flush=True)

            gateway.terminate()
            gateway.wait(timeout=10)
            for process in (worker, publisher):
                if process.wait(timeout=10):
                    raise RuntimeError(f"Session close failed for {process.args[0]}")
        finally:
            for process in reversed(children + profiles):
                if process.poll() is None:
                    process.kill()
                process.wait(timeout=10)
                if process.stdout:
                    process.stdout.close()
                if process.stdin:
                    process.stdin.close()


def main():
    """Parse benchmark settings and run the selected sender counts."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bin_dir", type=Path)
    parser.add_argument("--clients", type=int, nargs="+", default=[1, 8, 24])
    parser.add_argument("--orders", type=int, default=8000, help="Measured orders per client")
    parser.add_argument("--subscribers", type=int, default=1)
    parser.add_argument("--trials", type=int, default=5)
    parser.add_argument("--timeout", type=int, default=180)
    parser.add_argument("--profile-dir", type=Path, help="Write three macOS sample profiles")
    parser.add_argument("--profile-seconds", type=int, default=5)
    args = parser.parse_args()
    args.bin_dir = args.bin_dir.resolve()
    if not all(1 <= n <= 64 for n in args.clients) or not 1 <= args.orders <= 250000:
        parser.error("Expected 1–64 clients and 1–250000 orders per client")
    if not 1 <= args.subscribers <= 8:
        parser.error("Expected 1–8 public subscribers")
    if min(args.trials, args.profile_seconds, args.timeout) <= 0:
        parser.error("Trial count, timeout and profile duration must be positive")
    if args.profile_dir:
        if len(args.clients) != 1 or args.trials != 1:
            parser.error("Profile one workload using a single client count and --trials 1")
        args.profile_dir = args.profile_dir.resolve()
        args.profile_dir.mkdir(parents=True, exist_ok=True)

    print(
        "trial,clients,subscribers,metric,count,p50_ns,p99_ns,p999_ns,max_ns,orders_per_second",
        flush=True,
    )
    for trial in range(1, args.trials + 1):
        counts = args.clients if trial % 2 else reversed(args.clients)
        for senders in counts:
            run(args, senders, trial)


if __name__ == "__main__":
    main()
