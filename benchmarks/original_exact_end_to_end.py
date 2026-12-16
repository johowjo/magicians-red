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


def run(binary, graph, timeout, solution, extra_args=()):
    # wait4 provides this child's peak RSS, unlike cumulative RUSAGE_CHILDREN.
    with tempfile.TemporaryFile(mode="w+t") as log:
        start = time.perf_counter()
        process = subprocess.Popen([str(binary), str(graph), str(solution),
                                    *extra_args],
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
        if "facts" in fields:
            result["facts"] = int(fields["facts"])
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
    parallel_modes = tuple(f"parallel{threads}" for threads in (1, 2, 4, 8))
    parser.add_argument("--modes", nargs="+", choices=("cpu", "hip", *parallel_modes),
                        default=("cpu", "hip"))
    parser.add_argument("--serialize-output", action="store_true",
                        help="write the full solution to a temporary file")
    parser.add_argument("--validate", action="store_true",
                        help="check the first output of each mode against the archive")
    args = parser.parse_args()
    if args.repeats < 1 or args.timeout < 1:
        parser.error("repeats and timeout must be positive")
    if args.validate and not args.serialize_output:
        parser.error("--validate requires --serialize-output")
    results = []
    for program in args.program:
        graph = args.directory / f"{program}-hcd-exact.txt"
        samples = {mode: [] for mode in args.modes}
        validation = {}
        with tempfile.TemporaryDirectory(prefix="exact-pta-output-") as directory:
            for repetition in range(args.repeats):
                for mode in args.modes:
                    binary = ("pta_original_exact" if mode == "cpu" else
                              "pta_original_exact_hip" if mode == "hip" else
                              "pta_original_exact_parallel")
                    extra_args = ("--threads", mode.removeprefix("parallel")) if mode.startswith("parallel") else ()
                    solution = (Path(directory) / "solution.txt"
                                if args.serialize_output else Path("-"))
                    sample = run(args.build / binary, graph, args.timeout,
                                 solution, extra_args)
                    if args.serialize_output:
                        sample["solution_bytes"] = solution.stat().st_size
                        if args.validate and repetition == 0:
                            answer = args.directory / "input" / f"{program}_correct_soln_001.txt.gz"
                            check = subprocess.run(
                                ["python3", "tools/svf/check_original_solution.py",
                                 str(solution), str(answer)],
                                capture_output=True, text=True, check=True,
                                timeout=args.timeout)
                            validation[mode] = check.stdout.strip()
                            print(f"{program} {mode}: {validation[mode]}", flush=True)
                        solution.unlink()
                    samples[mode].append(sample)
                    print(f"{program} run={repetition + 1} {mode} "
                          f"wall_ms={sample['wall_ms']:.1f} "
                          f"rss_mib={sample['max_rss_kib'] / 1024:.1f}",
                          flush=True)
        summary = {"program": program,
                   "graph_sha256": hashlib.sha256(graph.read_bytes()).hexdigest(),
                   "samples": samples, "validation": validation}
        for mode in args.modes:
            summary[f"{mode}_wall_median_ms"] = statistics.median(
                x["wall_ms"] for x in samples[mode])
            summary[f"{mode}_peak_rss_max_kib"] = max(
                x["max_rss_kib"] for x in samples[mode])
        if "cpu" in samples and "hip" in samples:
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
