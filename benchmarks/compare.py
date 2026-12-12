"""Build and compare a Git baseline and the SIMX working tree in temporary storage."""

import argparse
import io
import os
from pathlib import Path
import re
import shlex
import statistics
import subprocess
import tempfile
import zipfile


REPO = Path(__file__).resolve().parents[1]
WORKLOADS = ("Limit match", "Cancel", "Replace", "Market match")
ENGINE_METRICS = re.compile(
    r"P50 latency\s*:\s*(\d+) ns.*?"
    r"P99 latency\s*:\s*(\d+) ns.*?"
    r"P99\.9 latency\s*:\s*(\d+) ns.*?"
    r"Total time\s*:\s*(\d+\.\d+) sec",
    re.DOTALL,
)


def positive_int(value):
    """Parse a strictly positive command-line integer."""
    number = int(value)
    if number < 1:
        raise argparse.ArgumentTypeError("must be a positive integer")
    return number


def build(engine, output, iterations):
    """Build one benchmark executable against a selected source tree."""
    compiler = shlex.split(os.environ.get("CXX", "c++"))
    sources = sorted((engine / "simx" / "src").glob("*.cpp"))
    if not sources:
        raise ValueError(f"No matching engine source files found in {engine}")
    flags = [
        "-std=c++17",
        "-O2",
        "-Wall",
        "-Wextra",
        f"-I{engine}",
        f"-I{engine / 'simx' / 'include'}",
        f"-I{REPO}",
    ]
    for program, source in (
        ("benchmark", REPO / "benchmarks" / "engine.cpp"),
        ("depth", REPO / "benchmarks" / "depth.cpp"),
    ):
        # Use the same harness source for both engines. Placing the copy outside
        # the repo ensures its quoted includes resolve through the variant's -I.
        harness = output / source.name
        harness.write_bytes(source.read_bytes())
        subprocess.run(
            [
                *compiler,
                *flags,
                f"-DSIMX_BENCHMARK_ORDERS={iterations}",
                *sources,
                harness,
                "-o",
                output / program,
            ],
            check=True,
        )


def measure(directory):
    """Run a benchmark binary and parse its report into named metrics."""
    output = subprocess.check_output([directory / "benchmark"], text=True)
    matches = ENGINE_METRICS.findall(output)
    if len(matches) != len(WORKLOADS):
        raise ValueError("Could not find the four standard benchmark results")
    result = {workload: tuple(map(float, metrics)) for workload, metrics in zip(WORKLOADS, matches)}
    output = subprocess.check_output([directory / "depth"], text=True)
    for line in output.splitlines():
        label, p50, p99, p999 = line.rsplit(" ", 3)
        result[label] = (float(p50), float(p99), float(p999))
    return result


def main():
    """Compare alternating baseline and working-tree matching measurements."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", help="Git commit, branch, or tag for the baseline")
    parser.add_argument("--trials", type=positive_int, default=6)
    parser.add_argument(
        "--iterations",
        type=positive_int,
        default=2_000_000,
        help="iterations per standard workload (default: 2000000)",
    )
    args = parser.parse_args()

    trials = {"Baseline": [], "Working tree": []}
    with tempfile.TemporaryDirectory(prefix="simx-compare-") as directory:
        scratch = Path(directory)
        commit = subprocess.check_output(
            ["git", "rev-parse", "--verify", "--end-of-options", f"{args.baseline}^{{commit}}"],
            cwd=REPO,
            text=True,
        ).strip()
        archive = subprocess.check_output(
            ["git", "archive", "--format=zip", commit, "simx"],
            cwd=REPO,
        )
        baseline = scratch / "baseline"
        working = scratch / "working"
        working.mkdir()
        print(f"Baseline {commit[:12]} vs. working tree", flush=True)
        with zipfile.ZipFile(io.BytesIO(archive)) as files:
            files.extractall(baseline)
        build(baseline, baseline, args.iterations)
        build(REPO, working, args.iterations)

        variants = [("Baseline", baseline), ("Working tree", working)]
        for trial in range(args.trials):
            order = variants if trial % 2 == 0 else reversed(variants)
            for label, path in order:
                print(f"Trial {trial + 1}/{args.trials} | {label}", flush=True)
                trials[label].append(measure(path))

    _print_comparison(trials)


def _print_comparison(trials):
    print("\nMedian of trial percentiles, in ns")
    print(f"{'Workload':<24} {'Version':<13} {'p50':>9} {'p99':>9} {'p99.9':>9} {'Loop s':>9}")
    for workload in trials["Baseline"][0]:
        for label, results in trials.items():
            medians = [
                statistics.median(column)
                for column in zip(*(result[workload] for result in results))
            ]
            timings = " ".join(f"{value:9.1f}" for value in medians[:3])
            loop = f"{medians[3]:9.3f}" if len(medians) == 4 else "        -"
            print(f"{workload:<24} {label:<13} {timings} {loop}")


if __name__ == "__main__":
    main()
