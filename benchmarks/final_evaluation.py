#!/usr/bin/env python3
"""Run the frozen tiny-AES full-program evaluation in the Nix dev shell."""

import csv
import hashlib
import io
import json
import statistics
import subprocess
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
WORKLOAD = ROOT / "build/full-program-corpus/tiny-aes-upstream-test.pta"
RESULT = ROOT / "benchmarks/results/final-evaluation-gfx1200.json"
EXPECTED_SHA256 = "f5a1a291a2fe82f683c5de76c71adbed2619cbe82261b185acf3690bad98672e"
VARIANTS = [
    "dense", "compact", "cardinality", "occupancy", "compact-active",
    "cardinality-active", "occupancy-active", "compact-bucketed",
    "cardinality-bucketed", "occupancy-bucketed",
]
CAMPAIGNS = 3
REPETITIONS = 9


def run_csv(args: list[str]) -> list[dict[str, str]]:
    output = subprocess.check_output(args, cwd=ROOT, text=True)
    return list(csv.DictReader(io.StringIO(output)))


def summarize(campaigns: list[dict]) -> dict:
    summary = {}
    for kind in ("cpu", "hip"):
        names = [f'{row["solver"]}:{row["threads"]}' if kind == "cpu"
                 else row["variant"]
                 for row in campaigns[0][kind]]
        for name in names:
            rows = [next(row for row in campaign[kind]
                         if (f'{row["solver"]}:{row["threads"]}' if kind == "cpu"
                             else row["variant"]) == name)
                    for campaign in campaigns]
            key = f"{kind}:{name}"
            summary[key] = {}
            for metric in ("solve_from_parsed_median_ms", "end_to_end_median_ms"):
                field = "median_ms" if kind == "hip" and metric.startswith("solve") else metric
                values = [float(row[field]) for row in rows]
                summary[key][metric] = {
                    "campaign_medians": values,
                    "median": statistics.median(values),
                    "min": min(values),
                    "max": max(values),
                }
    return summary


def save(report: dict) -> None:
    RESULT.parent.mkdir(parents=True, exist_ok=True)
    RESULT.write_text(json.dumps(report, indent=2) + "\n")


def main() -> None:
    actual_hash = hashlib.sha256(WORKLOAD.read_bytes()).hexdigest()
    if actual_hash != EXPECTED_SHA256:
        raise RuntimeError(f"workload hash mismatch: {actual_hash}")
    report = {
        "protocol": "docs/final-evaluation-protocol.md",
        "workload": str(WORKLOAD.relative_to(ROOT)),
        "workload_sha256": actual_hash,
        "gpu": "Radeon RX 9060 XT (gfx1200)",
        "repetitions_per_campaign": REPETITIONS,
        "task_bucket_limits": [32, 256],
        "protocol_commit": subprocess.check_output(
            ["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
        "campaigns": [],
    }
    try:
        for index in range(CAMPAIGNS):
            print(f"campaign {index + 1}/{CAMPAIGNS}: CPU", flush=True)
            cpu = run_csv([str(ROOT / "build/pta_bench"), str(WORKLOAD),
                           str(REPETITIONS), "8"])
            if len(cpu) != 6:
                raise RuntimeError(f"expected six CPU rows, got {len(cpu)}")
            rotated = VARIANTS[index:] + VARIANTS[:index]
            hip = []
            for variant in rotated:
                print(f"campaign {index + 1}/{CAMPAIGNS}: HIP {variant}", flush=True)
                rows = run_csv([str(ROOT / "build/pta_hip_representation_bench"),
                                str(WORKLOAD), str(REPETITIONS), variant])
                if len(rows) != 1:
                    raise RuntimeError(f"expected one HIP row for {variant}")
                hip.extend(rows)
            report["campaigns"].append({"index": index + 1, "cpu": cpu,
                                        "hip_order": rotated, "hip": hip})
            save(report)
        report["summary"] = summarize(report["campaigns"])
        report["status"] = "complete"
    except (OSError, subprocess.CalledProcessError, RuntimeError) as error:
        report["status"] = "failed"
        report["error"] = str(error)
        save(report)
        raise
    save(report)


if __name__ == "__main__":
    main()
