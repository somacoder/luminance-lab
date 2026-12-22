#!/usr/bin/env python3
"""Summarize repeated per-mode PresentMon captures."""

import argparse
import csv
import math
import random
import re
import sys
from collections import defaultdict
from pathlib import Path

from summarize_benchmark import median_interval, percentile

METRICS = (
    ("frame_interval", "Frame interval", ("MsBetweenPresents", "FrameTime")),
    ("present_api", "Time in Present API", ("MsInPresentAPI",)),
    ("cpu_busy", "CPU busy", ("MsCPUBusy", "CPUBusy")),
    ("cpu_wait", "CPU wait", ("MsCPUWait", "CPUWait")),
    ("gpu_time", "GPU time", ("MsGPUTime", "GPUTime")),
    ("gpu_busy", "GPU busy", ("MsGPUBusy", "GPUBusy")),
    ("display_latency", "Display latency", ("DisplayLatency",)),
)


def mode_from_path(path):
    match = re.search(r"[-.](wait|ring)\.presentmon\.csv$", str(path), re.IGNORECASE)
    if not match:
        raise ValueError(f"{path}: filename must end in '.wait.presentmon.csv' or '.ring.presentmon.csv'")
    return match.group(1).lower()


def read_captures(paths):
    samples = defaultdict(lambda: defaultdict(list))
    for path in paths:
        mode = mode_from_path(path)
        with path.open(newline="", encoding="utf-8-sig") as file:
            reader = csv.DictReader(file)
            if reader.fieldnames is None or "Application" not in reader.fieldnames:
                raise ValueError(f"{path}: missing the PresentMon Application column")
            available = {
                key: next((column for column in columns if column in reader.fieldnames), None)
                for key, _, columns in METRICS
            }
            if not any(available.values()):
                raise ValueError(f"{path}: none of the supported PresentMon duration columns were found")
            used_columns = ", ".join(column for column in available.values() if column)
            print(f"{path.name}: {used_columns}")
            for line, row in enumerate(reader, 2):
                if (row.get("Application") or "").strip().lower() != "luminancelab.exe":
                    continue
                for key, column in available.items():
                    if not column:
                        continue
                    value = (row.get(column) or "").strip()
                    if not value or value.upper() == "NA":
                        continue
                    try:
                        duration = float(value)
                    except ValueError as error:
                        raise ValueError(f"{path}:{line}: invalid {column} value {value!r}") from error
                    if not math.isfinite(duration) or duration < 0:
                        raise ValueError(f"{path}:{line}: invalid negative or nonfinite {column} value")
                    samples[mode][key].append(duration)
    if not samples or set(samples) != {"wait", "ring"}:
        raise ValueError("need successful PresentMon captures for both wait and ring modes")
    for mode in ("wait", "ring"):
        if not any(samples[mode].values()):
            raise ValueError(f"no usable LuminanceLab per-present samples were found for {mode} mode")
    return samples


def summarize(paths):
    samples = read_captures(paths)
    rng_seed = 20261222
    for mode in ("wait", "ring"):
        print(f"{mode}:")
        for key, label, _ in METRICS:
            values = samples[mode].get(key, [])
            if not values:
                print(f"  {label}: no usable values (not reported or unavailable for these presents)")
                continue
            rng = random.Random(rng_seed)
            rng_seed += 1
            median, low, high = median_interval(values, rng)
            ordered = sorted(values)
            p99 = ordered[math.ceil(0.99 * len(ordered)) - 1]
            print(
                f"  {label}: {len(values)} presents; median {median:.4f} ms "
                f"(95% frame-bootstrap CI {low:.4f}-{high:.4f}); "
                f"p99 {p99:.4f} ms; slowest {ordered[-1]:.4f} ms"
            )
    print(
        "  PresentMon display metrics may be NA for unpresented or occluded frames. "
        "CI resamples observed per-present durations; adjacent frames are correlated."
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path, nargs="+", help="Per-mode CSVs written by PresentMon")
    arguments = parser.parse_args()
    try:
        summarize(arguments.csv)
    except (OSError, ValueError) as error:
        print(f"PresentMon summary: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
