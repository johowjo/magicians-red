#!/usr/bin/env python3
"""Compare exact HIP Jacobi and dirty-node modes on archived graphs."""

import argparse
import hashlib
import json
import re
import statistics
import subprocess
from pathlib import Path


METRIC = re.compile(r"\b(epochs|solve_ms|free_gpu_bytes)=([0-9.]+)")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("program", nargs="+")
    parser.add_argument("--directory", type=Path,
                        default=Path("build/published-original-graphs"))
    parser.add_argument("--binary", type=Path,
                        default=Path("build/pta_original_exact_hip"))
    parser.add_argument("--output", type=Path,
                        default=Path("benchmarks/results/published-exact-hip-modes-gfx1200.json"))
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--timeout", type=int, default=120)
    args = parser.parse_args()
    if args.repeats < 1 or args.timeout < 1:
        parser.error("repeats and timeout must be positive")

    results = []
    for program in args.program:
        graph = args.directory / f"{program}-hcd-exact.txt"
        samples = {"jacobi": [], "active": []}
        epochs = {}
        for repetition in range(args.repeats):
            for mode in ("jacobi", "active"):
                command = [str(args.binary), str(graph), "-"]
                if mode == "jacobi":
                    command.append("--jacobi")
                result = subprocess.run(command, capture_output=True, text=True,
                                        check=True, timeout=args.timeout)
                metrics = dict(METRIC.findall(result.stderr))
                samples[mode].append(float(metrics["solve_ms"]))
                epochs[mode] = int(metrics["epochs"])
                print(f"{program} run={repetition + 1} {mode}="
                      f"{samples[mode][-1]:.3f} ms", flush=True)
        jacobi = statistics.median(samples["jacobi"])
        active = statistics.median(samples["active"])
        results.append({"program": program, "graph_sha256":
                        hashlib.sha256(graph.read_bytes()).hexdigest(),
                        "samples_ms": samples, "epochs_last_run": epochs,
                        "jacobi_median_ms": jacobi,
                        "active_median_ms": active,
                        "jacobi_over_active": jacobi / active})
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps({"measurement": "solve_ms reported by "
            "each HIP mode; excludes parse and output; modes run in pairs",
            "repeats": args.repeats, "results": results}, indent=2) + "\n")


if __name__ == "__main__":
    main()
