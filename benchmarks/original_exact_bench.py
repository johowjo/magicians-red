#!/usr/bin/env python3
"""Repeated solve-only timing for the exact archived graph CPU/HIP solvers."""

import argparse
import hashlib
import json
import re
import statistics
import subprocess
from pathlib import Path


SOLVE_MS = re.compile(r"\bsolve_ms=([0-9.]+)")


def run(binary, graph, timeout):
    result = subprocess.run([str(binary), str(graph), "-"],
                            capture_output=True, text=True, timeout=timeout,
                            check=True)
    match = SOLVE_MS.search(result.stderr)
    if not match:
        raise ValueError(f"no solve time from {binary}: {result.stderr}")
    return float(match[1])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("program")
    parser.add_argument("graph", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--build", type=Path, default=Path("build"))
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--timeout", type=int, default=120)
    args = parser.parse_args()
    if args.repeats < 1 or args.timeout < 1:
        parser.error("repeats and timeout must be positive")
    graph_bytes = args.graph.read_bytes()
    cpu = args.build / "pta_original_exact"
    hip = args.build / "pta_original_exact_hip"
    samples = {"cpu_ms": [], "hip_ms": []}
    for index in range(args.repeats):
        for name, binary in (("cpu_ms", cpu), ("hip_ms", hip)):
            value = run(binary, args.graph, args.timeout)
            samples[name].append(value)
            print(f"{args.program} run={index + 1} {name}={value:.3f}", flush=True)
    cpu_median = statistics.median(samples["cpu_ms"])
    hip_median = statistics.median(samples["hip_ms"])
    report = {
        "program": args.program,
        "graph": str(args.graph),
        "graph_sha256": hashlib.sha256(graph_bytes).hexdigest(),
        "measurement": "solve_ms reported by each solver; excludes parse and output",
        "repeats": args.repeats,
        "timeout_seconds_per_run": args.timeout,
        **samples,
        "cpu_median_ms": cpu_median,
        "hip_median_ms": hip_median,
        "cpu_over_hip_median": cpu_median / hip_median,
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n")
    print(f"median CPU/HIP={cpu_median / hip_median:.3f}x", flush=True)


if __name__ == "__main__":
    main()
