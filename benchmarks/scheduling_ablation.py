#!/usr/bin/env python3
"""Measure the representation by discovery-scheduling ablation."""

import argparse
import csv
import hashlib
import io
import json
from pathlib import Path
from statistics import median
import subprocess

from generators.stress_corpus import VERSION, workload, write_workload


VARIANTS = ("compact_chunks", "compact_active",
            "adaptive_cardinality", "adaptive_cardinality_active",
            "adaptive_occupancy", "adaptive_occupancy_active")


def measure(root, path, repetitions):
    result = subprocess.run(
        [str(root / "build/pta_hip_representation_bench"), str(path),
         str(repetitions)], check=True, capture_output=True, text=True)
    rows = {row["variant"]: row for row in
            csv.DictReader(io.StringIO(result.stdout))}
    if not all(name in rows for name in VARIANTS):
        raise RuntimeError(f"missing scheduling variants for {path}")
    return {name: {
        "median_ms": float(rows[name]["median_ms"]),
        "sampled_peak_pt_storage_bytes": int(
            rows[name]["sampled_peak_pt_storage_bytes"]),
        "conversions": int(rows[name]["conversions"]),
        "epochs": int(rows[name]["epochs"]),
        "diagnostic_setup_ms": float(rows[name]["setup_ms"]),
        "diagnostic_discovery_ms": float(rows[name]["discovery_ms"]),
        "diagnostic_active_readback_ms": float(
            rows[name]["active_readback_ms"]),
    } for name in VARIANTS}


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
    output = root / "build/scheduling-ablation"
    output.mkdir(parents=True, exist_ok=True)
    cases = {}
    heldout_record = json.loads((root / "benchmarks/results/"
                                "heldout-library-clients-gfx1200.json").read_text())
    for name in ("aes-modes-client", "heatshrink-static-client",
                 "heatshrink-dynamic-client"):
        path = root / "build/heldout-corpus" / (name + ".pta")
        if not path.exists():
            raise RuntimeError("run tools/svf/heldout_corpus.py first")
        expected_hash = heldout_record["cases"][name]["workload_sha256"]
        if hashlib.sha256(path.read_bytes()).hexdigest() != expected_hash:
            raise RuntimeError(f"held-out workload hash changed: {name}")
        cases[name] = (path, "held-out library client")
    for variables in (1024, 2048, 8192):
        name = f"indirect_growth_{variables}"
        path = output / (name + ".pta")
        write_workload(path, "indirect_growth", variables,
                       workload("indirect_growth", variables))
        cases[name] = (path, "synthetic indirect growth")
    path = output / "clustered_8192.pta"
    write_workload(path, "clustered", 8192, workload("clustered", 8192))
    cases["clustered_8192"] = (path, "synthetic no-indirect control")
    report = {
        "repetitions": args.repetitions,
        "campaigns": args.campaigns,
        "stress_generator_version": VERSION,
        "variants": list(VARIANTS),
        "cases": {},
    }
    for name, (path, kind) in cases.items():
        runs = [measure(root, path, args.repetitions)
                for _ in range(args.campaigns)]
        summary = {}
        for variant in VARIANTS:
            counts = {run[variant]["conversions"] for run in runs}
            epochs = {run[variant]["epochs"] for run in runs}
            if len(counts) != 1 or len(epochs) != 1:
                raise RuntimeError(f"unstable conversion/epoch count: {name}")
            medians = [run[variant]["median_ms"] for run in runs]
            summary[variant] = {
                "median_ms": median(medians),
                "campaign_medians_ms": medians,
                "conversions": counts.pop(),
                "epochs": epochs.pop(),
                "sampled_peak_pt_storage_bytes": max(
                    run[variant]["sampled_peak_pt_storage_bytes"]
                    for run in runs),
                "diagnostic_setup_ms": median(
                    run[variant]["diagnostic_setup_ms"] for run in runs),
                "diagnostic_discovery_ms": median(
                    run[variant]["diagnostic_discovery_ms"] for run in runs),
                "diagnostic_active_readback_ms": median(
                    run[variant]["diagnostic_active_readback_ms"]
                    for run in runs),
            }
        report["cases"][name] = {
            "kind": kind,
            "workload_sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
            "timing": summary,
        }
        print(name, flush=True)
    report_path = output / "report.json"
    report_path.write_text(json.dumps(report, indent=2) + "\n")
    print(f"wrote {report_path}")


if __name__ == "__main__":
    main()
