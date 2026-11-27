#!/usr/bin/env python3
"""Extract and measure a pinned subset of SVF's real-program-derived tests."""

import argparse
from collections import Counter
import csv
import io
import json
from pathlib import Path
import subprocess


REVISION = "2197e8f5a6c7357eb8ed9aa83d097ac5ead96bfa"
URL = "https://github.com/SVF-tools/Test-Suite.git"
CASES = ("swap-array", "swap-struct", "cond-swap", "swap-recursion")


def run(*args):
    return subprocess.run(args, check=True, capture_output=True, text=True).stdout


def prepare_source(path):
    if not (path / ".git").exists():
        run("git", "clone", "--no-checkout", URL, str(path))
    try:
        run("git", "-C", str(path), "cat-file", "-e", REVISION + "^{commit}")
    except subprocess.CalledProcessError:
        run("git", "-C", str(path), "fetch", "origin", REVISION)
    run("git", "-C", str(path), "checkout", "--quiet", "--detach", REVISION)
    assert run("git", "-C", str(path), "rev-parse", "HEAD").strip() == REVISION


def graph_stats(path, answer):
    counts = {kind: 0 for kind in ("addr", "copy", "load", "store")}
    edges = {kind: [] for kind in counts}
    locations = {}
    vars_count = objects = 0
    for line in path.read_text().splitlines():
        fields = line.split()
        if not fields:
            continue
        if fields[0] == "vars":
            vars_count = int(fields[1])
        elif fields[0] == "objects":
            objects = int(fields[1])
        elif fields[0] in counts:
            counts[fields[0]] += 1
            edges[fields[0]].append((int(fields[1]), int(fields[2])))
        elif fields[0] == "location":
            locations[int(fields[1])] = int(fields[2])
    points_to = {int(row[1]): set(map(int, row[2:]))
                 for line in answer.splitlines() if (row := line.split())
                 and row[0] == "pt"}
    set_sizes = [len(values) for values in points_to.values()]
    induced = {(locations[obj], target)
               for source, target in edges["load"]
               for obj in points_to[source]}
    induced.update((source, locations[obj])
                   for pointer, source in edges["store"]
                   for obj in points_to[pointer])
    all_copy = set(edges["copy"]) | induced
    copy_degree = Counter(source for source, _ in all_copy)
    total_pairs = sum(set_sizes)
    dense_set_bytes = vars_count * ((objects + 63) // 64) * 8
    csr_set_bytes = (vars_count + 1 + total_pairs) * 4
    return {"vars": vars_count, "objects": objects, **counts,
            "induced_copy_edges": len(induced),
            "points_to_pairs": total_pairs, "max_set": max(set_sizes),
            "nonempty_sets": sum(bool(size) for size in set_sizes),
            "set_size_histogram": dict(sorted(Counter(set_sizes).items())),
            "final_copy_edges": len(all_copy),
            "max_copy_out_degree": max(copy_degree.values(), default=0),
            "copy_edge_density": len(all_copy) / (vars_count * vars_count),
            "density": total_pairs / (vars_count * objects),
            "dense_set_bytes": dense_set_bytes,
            "final_csr_set_bytes": csr_set_bytes}


def bench(path, executable, repetitions):
    rows = list(csv.reader(io.StringIO(run(str(executable), str(path),
                                        str(repetitions), "4"))))
    header = rows[0]
    timings = {row[0]: dict(zip(header, row)) for row in rows[1:]
               if len(row) == len(header) and row[0] in
               ("reference", "worklist", "parallel", "hip_dense", "hip_worklist")}
    phase = next((row for row in rows if len(row) == 10 and row[0] == "hip_dense"), None)
    if phase:
        timings["hip_dense"]["epochs_median"] = phase[8]
        timings["hip_dense"]["kernel_launches_median"] = phase[9]
    return timings


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument("--repetitions", type=int, default=7)
    args = parser.parse_args()
    root = args.root.resolve()
    source = root / "build/pta-test-suite"
    output = root / "build/svf-corpus"
    output.mkdir(parents=True, exist_ok=True)
    prepare_source(source)
    results = {}
    for case in CASES:
        c_file = source / "src/complex_tests" / (case + ".c")
        bitcode = output / (case + ".bc")
        workload = output / (case + ".pta")
        run("clang", "-O0", "-Xclang", "-disable-O0-optnone",
            "-fno-discard-value-names", "-emit-llvm", "-c", str(c_file),
            "-o", str(bitcode))
        run(str(root / "build/svf-export/pta_svf_export"), str(bitcode), str(workload))
        answer = run(str(root / "build/pta_ref"), str(workload))
        hip_solver = root / "build/pta_hip_solver"
        if hip_solver.exists():
            assert run(str(hip_solver), str(workload)) == answer, case + ": HIP mismatch"
        benchmark = root / ("build/pta_hip_bench" if hip_solver.exists()
                            else "build/pta_bench")
        results[case] = {"graph": graph_stats(workload, answer),
                         "timing": bench(workload, benchmark, args.repetitions)}
    report = {"source": URL, "revision": REVISION,
              "repetitions": args.repetitions, "cases": results}
    (output / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
