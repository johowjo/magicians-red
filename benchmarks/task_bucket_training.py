#!/usr/bin/env python3
"""Tune propagation bucket limits on deterministic synthetic training graphs."""

import argparse
import csv
import hashlib
import io
import json
import math
from pathlib import Path
from statistics import median
import subprocess

from generators.stress_corpus import VERSION, workload, write_workload


CASES = (("mixed", 1024), ("wide_fanout", 1024),
         ("indirect_growth", 2048), ("clustered", 8192),
         ("adaptive_mix", 8192))
THRESHOLDS = ((16, 128), (32, 256), (64, 512))


def measure(root, path, repetitions, variant, limits=None):
    command = [str(root / "build/pta_hip_representation_bench"), str(path),
               str(repetitions), variant]
    if limits:
        command.extend(map(str, limits))
    result = subprocess.run(command, check=True, capture_output=True, text=True)
    rows = list(csv.DictReader(io.StringIO(result.stdout)))
    if len(rows) != 1:
        raise RuntimeError(f"unexpected benchmark rows: {variant}")
    row = rows[0]
    return {"median_ms": float(row["median_ms"]),
            "epochs": int(row["epochs"]),
            "conversions": int(row["conversions"]),
            "scheduling_ms_diagnostic": float(row["scheduling_ms"]),
            "bucket_sources": [int(row[f"{size}_sources"])
                               for size in ("tiny", "medium", "large")]}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path,
                        default=Path(__file__).resolve().parents[1])
    parser.add_argument("--repetitions", type=int, default=9)
    parser.add_argument("--campaigns", type=int, default=3)
    args = parser.parse_args()
    if args.repetitions < 1 or args.campaigns < 1:
        parser.error("repetitions and campaigns must be positive")
    root = args.root.resolve()
    output = root / "build/task-bucket-training"
    output.mkdir(parents=True, exist_ok=True)
    report = {"kind": "synthetic training only; no full-program timing",
              "stress_generator_version": VERSION,
              "gpu": "Radeon RX 9060 XT (gfx1200)",
              "wavefront_width": 32,
              "bucket_block_threads": [32, 64, 256],
              "repetitions": args.repetitions,
              "campaigns": args.campaigns,
              "thresholds": [list(pair) for pair in THRESHOLDS],
              "cases": {}}
    for profile, variables in CASES:
        name = f"{profile}_{variables}"
        path = output / f"{name}.pta"
        write_workload(path, profile, variables, workload(profile, variables))
        variants = [("compact_active", "compact-active", None)]
        variants += [(f"bucketed_{a}_{b}", "compact-bucketed", (a, b))
                     for a, b in THRESHOLDS]
        results = {}
        for label, variant, limits in variants:
            runs = [measure(root, path, args.repetitions, variant, limits)
                    for _ in range(args.campaigns)]
            if len({run["epochs"] for run in runs}) != 1:
                raise RuntimeError(f"unstable epoch count: {name} {label}")
            results[label] = {
                "median_ms": median(run["median_ms"] for run in runs),
                "campaign_medians_ms": [run["median_ms"] for run in runs],
                "epochs": runs[0]["epochs"],
                "bucket_sources": runs[0]["bucket_sources"],
                "scheduling_ms_diagnostic": median(
                    run["scheduling_ms_diagnostic"] for run in runs),
            }
        report["cases"][name] = {
            "workload_sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
            "timing": results,
        }
        print(name, flush=True)
    scores = {}
    for a, b in THRESHOLDS:
        label = f"bucketed_{a}_{b}"
        ratios = [case["timing"][label]["median_ms"] /
                  case["timing"]["compact_active"]["median_ms"]
                  for case in report["cases"].values()]
        scores[label] = math.exp(sum(map(math.log, ratios)) / len(ratios))
    selected = min(scores, key=scores.get)
    report["geometric_mean_ratio_to_active"] = scores
    report["selected_thresholds"] = list(map(int, selected.split("_")[1:]))
    joint_variants = (
        ("adaptive_cardinality_active", "cardinality-active"),
        ("adaptive_cardinality_bucketed", "cardinality-bucketed"),
        ("adaptive_occupancy_active", "occupancy-active"),
        ("adaptive_occupancy_bucketed", "occupancy-bucketed"),
    )
    for profile, variables in CASES:
        name = f"{profile}_{variables}"
        path = output / f"{name}.pta"
        results = report["cases"][name]["timing"]
        for label, variant in joint_variants:
            limits = report["selected_thresholds"] if "bucketed" in label else None
            runs = [measure(root, path, args.repetitions, variant, limits)
                    for _ in range(args.campaigns)]
            if len({run["epochs"] for run in runs}) != 1 or len(
                    {run["conversions"] for run in runs}) != 1:
                raise RuntimeError(f"unstable epochs or conversions: {name} {label}")
            results[label] = {
                "median_ms": median(run["median_ms"] for run in runs),
                "campaign_medians_ms": [run["median_ms"] for run in runs],
                "epochs": runs[0]["epochs"],
                "conversions": runs[0]["conversions"],
                "bucket_sources": runs[0]["bucket_sources"],
                "scheduling_ms_diagnostic": median(
                    run["scheduling_ms_diagnostic"] for run in runs),
            }
        print(f"{name}: joint", flush=True)
    path = output / "report.json"
    path.write_text(json.dumps(report, indent=2) + "\n")
    print(f"selected {report['selected_thresholds']}; wrote {path}")


if __name__ == "__main__":
    main()
