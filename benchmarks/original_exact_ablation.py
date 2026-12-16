#!/usr/bin/env python3
"""Four-way update/filtering ablation on archived exact constraint graphs."""

import argparse
import hashlib
import json
import re
import statistics
import subprocess
import tempfile
from pathlib import Path


MODES = {
    "jacobi": "--jacobi",
    "jacobi_dirty": "--jacobi-dirty",
    "inplace": "--inplace",
    "inplace_dirty": None,
}
METRIC = re.compile(r"\b(epochs|solve_ms|gpu_buffer_bytes|mode)=([\w.]+)")


def solve(binary, graph, output, mode, timeout):
    command = [str(binary), str(graph), str(output)]
    if MODES[mode]:
        command.append(MODES[mode])
    result = subprocess.run(command, capture_output=True, text=True,
                            check=True, timeout=timeout)
    fields = dict(METRIC.findall(result.stderr))
    if not all(key in fields for key in ("epochs", "solve_ms", "gpu_buffer_bytes")):
        raise ValueError(f"missing metrics from {mode}: {result.stderr}")
    return {
        "solve_ms": float(fields["solve_ms"]),
        "epochs": int(fields["epochs"]),
        "gpu_buffer_bytes": int(fields["gpu_buffer_bytes"]),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("program", nargs="+")
    parser.add_argument("--directory", type=Path,
                        default=Path("build/published-original-graphs"))
    parser.add_argument("--binary", type=Path,
                        default=Path("build/pta_original_exact_hip"))
    parser.add_argument("--output", type=Path,
                        default=Path("benchmarks/results/published-exact-ablation-gfx1200.json"))
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--timeout", type=int, default=180)
    args = parser.parse_args()
    if args.repeats < 1 or args.timeout < 1:
        parser.error("repeats and timeout must be positive")

    report = {
        "measurement": "fresh-process HIP solve_ms; graph parsing and solution output excluded",
        "design": "Jacobi/in-place crossed with full sweep/dirty filtering",
        "repeats": args.repeats,
        "validation": "new modes checked against archived complete solution before timing",
        "results": [],
    }
    modes = tuple(MODES)
    for program in args.program:
        graph = args.directory / f"{program}-hcd-exact.txt"
        answer = args.directory / "input" / f"{program}_correct_soln_001.txt.gz"
        validation = {}
        with tempfile.TemporaryDirectory(prefix="exact-ablation-") as directory:
            solution = Path(directory) / "solution.txt"
            for mode in ("jacobi_dirty", "inplace"):
                solve(args.binary, graph, solution, mode, args.timeout)
                check = subprocess.run(
                    ["python3", "tools/svf/check_original_solution.py",
                     str(solution), str(answer)],
                    capture_output=True, text=True, check=True,
                    timeout=args.timeout)
                validation[mode] = check.stdout.strip()
                print(f"{program} {mode}: {validation[mode]}", flush=True)

        samples = {mode: [] for mode in modes}
        for repetition in range(args.repeats):
            # Rotate order to avoid always running the same mode first.
            order = modes[repetition % len(modes):] + modes[:repetition % len(modes)]
            for mode in order:
                sample = solve(args.binary, graph, "-", mode, args.timeout)
                samples[mode].append(sample)
                print(f"{program} run={repetition + 1} {mode}: "
                      f"{sample['solve_ms']:.3f} ms", flush=True)

        median = {mode: statistics.median(sample["solve_ms"] for sample in rows)
                  for mode, rows in samples.items()}
        report["results"].append({
            "program": program,
            "graph_sha256": hashlib.sha256(graph.read_bytes()).hexdigest(),
            "validation": validation,
            "samples": samples,
            "median_solve_ms": median,
            "jacobi_over_inplace_dirty": median["jacobi"] / median["inplace_dirty"],
            "jacobi_over_jacobi_dirty": median["jacobi"] / median["jacobi_dirty"],
            "jacobi_over_inplace": median["jacobi"] / median["inplace"],
        })
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
