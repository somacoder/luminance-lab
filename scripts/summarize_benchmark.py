#!/usr/bin/env python3
"""Summarize Luminance Lab's per-frame sync benchmark without third-party packages."""

import argparse
import csv
import math
import random
import statistics
import sys
from collections import defaultdict
from pathlib import Path

METRICS = (
    ("cpu_frame_ms", "CPU frame"),
    ("present_call_ms", "Present call"),
    ("gpu_ms", "GPU timestamp"),
)
BOOTSTRAPS = 5000


def percentile(sorted_values, probability):
    position = (len(sorted_values) - 1) * probability
    lower = math.floor(position)
    upper = math.ceil(position)
    fraction = position - lower
    return sorted_values[lower] * (1 - fraction) + sorted_values[upper] * fraction


def median_interval(values, rng):
    estimates = sorted(statistics.median(rng.choices(values, k=len(values))) for _ in range(BOOTSTRAPS))
    return statistics.median(values), percentile(estimates, 0.025), percentile(estimates, 0.975)


def read_samples(paths):
    groups = defaultdict(list)
    required = {"trial", "mode", "frame", *(column for column, _ in METRICS)}
    if not paths:
        raise ValueError("provide at least one benchmark CSV")
    for path in paths:
        with path.open(newline="", encoding="utf-8-sig") as file:
            reader = csv.DictReader(file)
            if reader.fieldnames is None or not required.issubset(reader.fieldnames):
                raise ValueError(f"{path}: expected columns: {', '.join(sorted(required))}")
            for line, row in enumerate(reader, 2):
                mode = row["mode"].strip()
                if mode not in ("wait", "ring"):
                    raise ValueError(f"{path}:{line}: unexpected benchmark mode {mode!r}")
                try:
                    int(row["trial"])
                    int(row["frame"])
                    values = [float(row[column]) for column, _ in METRICS]
                except (TypeError, ValueError) as error:
                    raise ValueError(f"{path}:{line}: invalid benchmark sample: {error}") from error
                if not all(math.isfinite(value) and value >= 0 for value in values):
                    raise ValueError(f"{path}:{line}: frame times must be finite and nonnegative")
                groups[mode].append((int(row["trial"]), values))
    if not groups or set(groups) != {"wait", "ring"}:
        raise ValueError("need non-empty 'wait' and 'ring' measurements")
    return groups


def summarize(paths):
    groups = read_samples(paths)
    rng = random.Random(20261222)
    summaries = {}
    for mode in ("wait", "ring"):
        samples = groups[mode]
        print(f"{mode}: {len(samples)} measured frames")
        summaries[mode] = []
        for index, (_, label) in enumerate(METRICS):
            values = [sample[index] for _, sample in samples]
            median, low, high = median_interval(values, rng)
            ordered = sorted(values)
            p99 = ordered[math.ceil(0.99 * len(ordered)) - 1]
            slowest = ordered[-1]
            summaries[mode].append(median)
            print(
                f"  {label}: median {median:.4f} ms "
                f"(95% frame-bootstrap CI {low:.4f}-{high:.4f}); "
                f"p99 {p99:.4f} ms; slowest {slowest:.4f} ms"
            )
        for trial in sorted({trial for trial, _ in samples}):
            trial_cpu = sorted(values[0] for sample_trial, values in samples if sample_trial == trial)
            print(
                f"  Trial {trial} CPU frame: median {statistics.median(trial_cpu):.4f} ms; "
                f"p99 {trial_cpu[math.ceil(0.99 * len(trial_cpu)) - 1]:.4f} ms"
            )
    wait_cpu, ring_cpu = summaries["wait"][0], summaries["ring"][0]
    if wait_cpu > 0:
        print(f"  Fenced-ring CPU-frame median vs wait-each-frame: "
              f"{(wait_cpu - ring_cpu) / wait_cpu * 100:+.1f}%")
    print(
        "  CI resamples frames within each mode; adjacent frames are correlated. "
        "Use the per-trial CSV and repeated PresentMon captures to assess run-to-run variance."
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path, nargs="+", help="CSV file(s) written by LuminanceLab --benchmark")
    arguments = parser.parse_args()
    try:
        summarize(arguments.csv)
    except (OSError, ValueError) as error:
        print(f"benchmark summary: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
