"""Compare idle journal scan time using the same archives and disposable PostgreSQL."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from datetime import date, timedelta
from inspect import signature
import os
from pathlib import Path
from statistics import median
import subprocess
import sys
import tempfile
from time import perf_counter_ns

from benchmark_support import ROOT, start_postgres


def time_scans():
    """Warm one connection and print the mean scan time in milliseconds."""
    from services import history  # pylint: disable=import-outside-toplevel

    runtime, bin_dir, scans = sys.argv[1:]
    with ExitStack() as stack:
        connections = [
            stack.enter_context(history.connect(os.environ["SIMX_HISTORY_DSN"], name))
            for name in history.SCHEMAS
        ]
        options = {}
        # The comparison also loads Ingester from earlier checkouts.
        if "writers" in signature(history.Ingester).parameters:
            options["writers"] = stack.enter_context(ThreadPoolExecutor(max_workers=2))
        ingester = history.Ingester(connections, history.NativeSnapshots(Path(bin_dir)), **options)
        history.scan(ingester, Path(runtime))
        started = perf_counter_ns()
        for _ in range(int(scans)):
            if history.scan(ingester, Path(runtime)):
                raise RuntimeError("An idle scan wrote new records")
        print((perf_counter_ns() - started) / int(scans) / 1_000_000)


def _seed_journals(runtime, journals):
    sys.path.insert(0, str(ROOT))
    from services.history import FORMAT, HEADER, RECORD  # pylint: disable=import-outside-toplevel

    partition = runtime / "0"
    partition.mkdir(parents=True)
    journal = HEADER.pack(FORMAT) + b"".join(
        RECORD.pack(*fields, *([0] * (20 - len(fields))))
        for fields in ((2, 0, 100), (1, 1), (6, 2))
    )
    for index in range(journals):
        day = date(2026, 1, 1) + timedelta(days=index)
        (partition / f"{day:%Y%m%d}.journal").write_bytes(journal)


def main():
    """Seed closed sessions, then alternate baseline and candidate processes."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path, help="Baseline checkout")
    parser.add_argument("--bin-dir", type=Path, default=ROOT / "bin")
    parser.add_argument("--journals", type=int, default=64)
    parser.add_argument("--scans", type=int, default=100)
    parser.add_argument("--trials", type=int, default=5)
    args = parser.parse_args()
    if min(args.journals, args.scans, args.trials) <= 0:
        parser.error("Journals, scans and trials must be positive")

    with ExitStack() as cleanup:
        work = Path(
            cleanup.enter_context(tempfile.TemporaryDirectory(prefix="simx-scan-", dir="/tmp"))
        )
        runtime = work / "runtime"
        _seed_journals(runtime, args.journals)
        env = os.environ.copy()
        start_postgres(work, env, cleanup)
        checkouts = {"baseline": args.baseline.resolve(), "candidate": ROOT}
        samples = {label: [] for label in checkouts}
        command = [
            sys.executable,
            "-c",
            "from history_scan import time_scans; time_scans()",
            runtime,
            args.bin_dir.resolve(),
            str(args.scans),
        ]
        for trial in range(args.trials):
            order = list(checkouts) if trial % 2 == 0 else list(reversed(checkouts))
            for label in order:
                root = checkouts[label]
                env["PYTHONPATH"] = os.pathsep.join((str(root), str(ROOT / "benchmarks")))
                result = subprocess.check_output(command, cwd=root, env=env, text=True)
                samples[label].append(float(result))
        for label, values in samples.items():
            print(f"{label}: median {median(values):.3f} ms/scan, trials {values}")


if __name__ == "__main__":
    main()
