#!/usr/bin/env python3
"""Deterministic representation and propagation stress workloads.

Run inside the flake development shell after building the C++/HIP targets.
The graphs deliberately vary one property at a time where possible.
"""

import argparse
from collections import Counter
import csv
import io
import json
from pathlib import Path
import subprocess


VERSION = 1
PROFILES = ("singletons", "mixed", "clustered", "scattered",
            "wide_fanout", "indirect_growth", "adaptive_mix")


def command(*args):
    return subprocess.run(args, check=True, capture_output=True, text=True).stdout


def workload(profile, variables):
    objects = variables // 2
    graph = {kind: set() for kind in ("addr", "copy", "load", "store")}
    if profile == "singletons":
        for node in range(objects):
            graph["addr"].add((node, node))
    elif profile == "mixed":
        # 128 singleton, 64 four-element, 16 32-element, and four
        # 256-element sources. Each propagates once to a separate sink.
        source = 0
        scale = variables // 1024
        for size, count in ((1, 128 * scale), (4, 64 * scale),
                            (32, 16 * scale), (256, 4 * scale)):
            for group in range(count):
                for offset in range(size):
                    graph["addr"].add((source, (group * 17 + offset) % objects))
                graph["copy"].add((source, source + objects // 2))
                source += 1
    elif profile in ("clustered", "scattered"):
        # Same set sizes and copy topology; only object-ID locality differs.
        groups = 32 * (variables // 1024)
        for group in range(groups):
            for offset in range(32):
                obj = ((group * 32 + offset) if profile == "clustered"
                       else (group + offset * (objects // 32))) % objects
                graph["addr"].add((group, obj))
            for sink in range(8):
                graph["copy"].add((group, groups + group * 8 + sink))
    elif profile == "wide_fanout":
        for obj in range(min(256, objects)):
            graph["addr"].add((0, obj))
        for sink in range(1, objects):
            graph["copy"].add((0, sink))
    elif profile == "adaptive_mix":
        # Equal-cardinality sets with very different chunk occupancy. Each
        # source copies to four sinks, so the policy is exercised twice.
        for group in range(64):
            for offset in range(256):
                obj = ((group * 256 + offset) if group < 32
                       else (group + offset * (objects // 256))) % objects
                graph["addr"].add((group, obj))
            for sink in range(4):
                graph["copy"].add((group, 64 + group * 4 + sink))
    elif profile == "indirect_growth":
        fanout = min(256, objects // 4)
        for obj in range(fanout):
            graph["addr"].add((0, obj))
            graph["addr"].add((1, fanout + obj))
        for sink in range(2, 10):
            graph["load"].add((0, sink))
        graph["store"].add((0, 1))
    else:
        raise ValueError(profile)
    return graph


def write_workload(path, profile, variables, graph):
    objects = variables // 2
    with path.open("w") as output:
        output.write(f"pta-v1\n# stress-corpus-v{VERSION} {profile}\n")
        output.write(f"vars {variables}\nobjects {objects}\n")
        for obj in range(objects):
            output.write(f"location {obj} {objects + obj}\n")
        for kind in ("addr", "copy", "load", "store"):
            for first, second in sorted(graph[kind]):
                output.write(f"{kind} {first} {second}\n")


def parse_answer(output):
    return {int(row[1]): set(map(int, row[2:]))
            for line in output.splitlines() if (row := line.split())
            and row[0] == "pt"}


def describe(graph, answer, variables):
    objects = variables // 2
    sizes = [len(answer[node]) for node in range(variables)]
    occupied_words = sum(len({obj // 64 for obj in values})
                         for values in answer.values())
    induced = {(objects + obj, destination)
               for pointer, destination in graph["load"]
               for obj in answer[pointer]}
    induced.update((source, objects + obj)
                   for pointer, source in graph["store"]
                   for obj in answer[pointer])
    return {
        "variables": variables, "objects": objects,
        "constraints": {kind: len(pairs) for kind, pairs in graph.items()},
        "induced_copy_edges": len(induced),
        "final_copy_edges": len(induced | graph["copy"]),
        "points_to_pairs": sum(sizes),
        "nonempty_sets": sum(size > 0 for size in sizes),
        "max_set_size": max(sizes),
        "set_size_histogram": dict(sorted(Counter(sizes).items())),
        "points_to_density": sum(sizes) / (variables * objects),
        "occupied_64bit_words": occupied_words,
        "dense_set_bytes": variables * ((objects + 63) // 64) * 8,
        "final_csr_bytes": (variables + 1 + sum(sizes)) * 4,
    }


def benchmark(executable, path, repetitions):
    output = command(str(executable), str(path), str(repetitions), "4")
    rows = list(csv.reader(io.StringIO(output)))
    header = rows[0]
    solvers = ("reference", "worklist", "parallel", "hip_dense", "hip_worklist",
               "hip_worklist_chunk_indexed")
    timings = {row[0]: dict(zip(header, row)) for row in rows[1:]
               if len(row) == len(header) and row[0] in solvers}
    phase = next((row for row in rows if len(row) == 10 and
                  row[0] == "hip_dense"), None)
    if phase:
        timings["hip_dense"]["epochs_median"] = phase[8]
        timings["hip_dense"]["kernel_launches_median"] = phase[9]
    return timings


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument("--variables", type=int, default=1024)
    parser.add_argument("--repetitions", type=int, default=5)
    parser.add_argument("--generate-only", action="store_true")
    args = parser.parse_args()
    if args.variables < 1024 or args.variables % 1024:
        parser.error("--variables must be at least 1024 and divisible by 1024")
    if args.repetitions < 1:
        parser.error("--repetitions must be positive")
    root = args.root.resolve()
    output = root / "build/stress-corpus" / str(args.variables)
    output.mkdir(parents=True, exist_ok=True)
    cases = {}
    reference = root / "build/pta_ref"
    hip_solver = root / "build/pta_hip_solver"
    bench = root / ("build/pta_hip_bench" if hip_solver.exists()
                    else "build/pta_bench")
    for profile in PROFILES:
        graph = workload(profile, args.variables)
        path = output / (profile + ".pta")
        write_workload(path, profile, args.variables, graph)
        if args.generate_only:
            continue
        cpu = command(str(reference), str(path))
        if hip_solver.exists():
            gpu = command(str(hip_solver), str(path))
            if cpu != gpu:
                raise RuntimeError(f"CPU/HIP mismatch: {profile}")
        cases[profile] = {"graph": describe(graph, parse_answer(cpu), args.variables),
                          "timing": benchmark(bench, path, args.repetitions)}
    if args.generate_only:
        print(output)
        return
    clustered = cases["clustered"]["graph"]
    scattered = cases["scattered"]["graph"]
    if (clustered["set_size_histogram"] != scattered["set_size_histogram"] or
            clustered["points_to_pairs"] != scattered["points_to_pairs"] or
            clustered["occupied_64bit_words"] >=
            scattered["occupied_64bit_words"]):
        raise RuntimeError("clustered/scattered comparison lost its controls")
    if cases["indirect_growth"]["graph"]["induced_copy_edges"] == 0:
        raise RuntimeError("indirect profile did not discover copy edges")
    report = {"generator_version": VERSION, "variables": args.variables,
              "repetitions": args.repetitions, "hip": hip_solver.exists(),
              "cases": cases}
    (output / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
