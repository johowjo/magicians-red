#!/usr/bin/env python3
"""Measure exact-solver wall time and peak host RSS per process."""

import argparse
import hashlib
import json
import os
import re
import signal
import statistics
import subprocess
import tempfile
import time
from pathlib import Path


FIELDS = re.compile(r"\b([a-z_]+)=([0-9.]+)")


def run(binary, graph, timeout, solution):
    # wait4 provides this child's peak RSS, unlike cumulative RUSAGE_CHILDREN.
    with tempfile.TemporaryFile(mode="w+t") as log:
        start = time.perf_counter()
        process = subprocess.Popen([str(binary), str(graph), str(solution)],
                                   stdout=subprocess.DEVNULL, stderr=log)
        def timeout_handler(_signum, _frame):
            raise TimeoutError(f"{binary} exceeded {timeout} seconds")
        previous_handler = signal.signal(signal.SIGALRM, timeout_handler)
        signal.setitimer(signal.ITIMER_REAL, timeout)
        try:
            _, status, usage = os.wait4(process.pid, 0)
        except TimeoutError:
            process.kill()
            os.wait4(process.pid, 0)
            raise
        finally:
            signal.setitimer(signal.ITIMER_REAL, 0)
            signal.signal(signal.SIGALRM, previous_handler)
        wall_ms = (time.perf_counter() - start) * 1000
        process.returncode = os.waitstatus_to_exitcode(status)
        log.seek(0)
        output = log.read()
        if process.returncode:
            raise RuntimeError(f"{binary} exited {process.returncode}: {output}")
        fields = dict(FIELDS.findall(output))
        result = {"wall_ms": wall_ms, "max_rss_kib": usage.ru_maxrss,
                  "solve_ms": float(fields["solve_ms"])}
        if "gpu_buffer_bytes" in fields:
            result["gpu_buffer_bytes"] = int(fields["gpu_buffer_bytes"])
            result["gpu_observed_delta_bytes"] = int(
                fields["gpu_observed_delta_bytes"])
        return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("program", nargs="+")
    parser.add_argument("--directory", type=Path,
                        default=Path("build/published-original-graphs"))
    parser.add_argument("--build", type=Path, default=Path("build"))
    parser.add_argument("--output", type=Path,
                        default=Path("benchmarks/results/published-exact-wall-memory-gfx1200.json"))
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--timeout", type=int, default=120)
    parser.add_argument("--modes", nargs="+", choices=("cpu", "hip"),
                        default=("cpu", "hip"))
    parser.add_argument("--serialize-output", action="store_true",
                        help="write the full solution to a temporary file")
    args = parser.parse_args()
    if args.repeats < 1 or args.timeout < 1:
        parser.error("repeats and timeout must be positive")
    results = []
    for program in args.program:
        graph = args.directory / f"{program}-hcd-exact.txt"
        samples = {"cpu": [], "hip": []}
        with tempfile.TemporaryDirectory(prefix="exact-pta-output-") as directory:
            for repetition in range(args.repeats):
                for mode in args.modes:
                    binary = ("pta_original_exact" if mode == "cpu"
                              else "pta_original_exact_hip")
                    solution = (Path(directory) / "solution.txt"
                                if args.serialize_output else Path("-"))
                    sample = run(args.build / binary, graph, args.timeout, solution)
                    if args.serialize_output:
                        sample["solution_bytes"] = solution.stat().st_size
                        solution.unlink()
                    samples[mode].append(sample)
                    print(f"{program} run={repetition + 1} {mode} "
                          f"wall_ms={sample['wall_ms']:.1f} "
                          f"rss_mib={sample['max_rss_kib'] / 1024:.1f}",
                          flush=True)
        summary = {"program": program,
                   "graph_sha256": hashlib.sha256(graph.read_bytes()).hexdigest(),
                   "samples": samples}
        for mode in args.modes:
            summary[f"{mode}_wall_median_ms"] = statistics.median(
                x["wall_ms"] for x in samples[mode])
            summary[f"{mode}_peak_rss_max_kib"] = max(
                x["max_rss_kib"] for x in samples[mode])
        if samples["cpu"] and samples["hip"]:
            summary["cpu_over_hip_wall"] = (
                summary["cpu_wall_median_ms"] / summary["hip_wall_median_ms"])
        if "hip" in samples:
            summary["hip_gpu_buffer_bytes"] = samples["hip"][0]["gpu_buffer_bytes"]
            summary["hip_gpu_observed_delta_max_bytes"] = max(
                x["gpu_observed_delta_bytes"] for x in samples["hip"])
        results.append(summary)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps({"measurement": "fresh process wall "
            "time from graph read through " + ("full solution file output" if
            args.serialize_output else "fixed point without solution output") +
            "; host max RSS from wait4; GPU bytes from HIP solver",
            "serialize_output": args.serialize_output,
            "modes": args.modes,
            "repeats": args.repeats, "results": results},
            indent=2) + "\n")


if __name__ == "__main__":
    main()
