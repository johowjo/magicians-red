#!/usr/bin/env python3
"""Reproduce pinned library-plus-client workloads for held-out evaluation."""

import argparse
import csv
import hashlib
import io
import json
from pathlib import Path

from corpus import bench, graph_stats, run
from real_corpus import CLANG_FLAGS, SOURCES, compile_source, pin_source


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def case(root, output, name, sources):
    parts = []
    for index, (source, flags) in enumerate(sources):
        bitcode = output / f"{name}-{index}.bc"
        compile_source(source, bitcode, *flags)
        parts.append(bitcode)
    linked = output / f"{name}.bc"
    run("llvm-link", *(str(part) for part in parts), "-o", str(linked))
    workload = output / f"{name}.pta"
    exporter = root / "build/svf-export/pta_svf_export"
    run(str(exporter), str(linked), str(workload))
    repeated = output / f"{name}.repeat.pta"
    run(str(exporter), str(linked), str(repeated))
    if workload.read_bytes() != repeated.read_bytes():
        raise RuntimeError(f"{name}: nondeterministic export")
    repeated.unlink()
    return workload, linked


def representation_bench(root, workload, repetitions):
    output = run(str(root / "build/pta_hip_representation_bench"),
                 str(workload), str(repetitions))
    rows = list(csv.DictReader(io.StringIO(output)))
    return {row["variant"]: {
        "median_ms": float(row["median_ms"]),
        "directory_bytes": int(row["directory_bytes"]),
        "sampled_peak_pt_storage_bytes": int(row["sampled_peak_pt_storage_bytes"]),
        "conversions": int(row["conversions"]),
        "conversion_bytes": int(row["conversion_bytes"]),
        "conversion_ms": float(row["conversion_ms"]),
    } for row in rows}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path,
                        default=Path(__file__).resolve().parents[2])
    parser.add_argument("--repetitions", type=int, default=9)
    args = parser.parse_args()
    if args.repetitions < 1:
        parser.error("repetitions must be positive")
    root = args.root.resolve()
    output = root / "build/heldout-corpus"
    output.mkdir(parents=True, exist_ok=True)
    checkouts = {"tiny-aes-c": root / "build/real-tiny-aes",
                 "heatshrink": root / "build/real-heatshrink"}
    for name, path in checkouts.items():
        pin_source(path, *SOURCES[name])
    aes = checkouts["tiny-aes-c"]
    heatshrink = checkouts["heatshrink"]
    clients = root / "tools/svf/clients"
    shim = root / "tools/svf/byte_libc.c"
    aes_flags = ("-DECB=1", "-DCBC=1", "-DCTR=1")
    static_flags = ("-DHEATSHRINK_DYNAMIC_ALLOC=0",)
    dynamic_flags = ("-DHEATSHRINK_DYNAMIC_ALLOC=1",)
    cases = {
        "aes-modes-client": [
            (aes / "aes.c", aes_flags),
            (clients / "aes_modes.c", (*aes_flags, "-I", str(aes))),
            (shim, ())],
        "heatshrink-static-client": [
            (heatshrink / "heatshrink_encoder.c", static_flags),
            (heatshrink / "heatshrink_decoder.c", static_flags),
            (clients / "heatshrink_roundtrip.c",
             (*static_flags, "-I", str(heatshrink))),
            (shim, ())],
        "heatshrink-dynamic-client": [
            (heatshrink / "heatshrink_encoder.c", dynamic_flags),
            (heatshrink / "heatshrink_decoder.c", dynamic_flags),
            (clients / "heatshrink_dynamic.c",
             (*dynamic_flags, "-I", str(heatshrink))),
            (shim, ())],
    }
    report = {
        "kind": "held-out library units with closed-world clients",
        "sources": {name: {"url": SOURCES[name][0],
                           "revision": SOURCES[name][1]}
                    for name in checkouts},
        "clang_flags": list(CLANG_FLAGS),
        "repetitions": args.repetitions,
        "cases": {},
    }
    for name, sources in cases.items():
        workload, bitcode = case(root, output, name, sources)
        answer = run(str(root / "build/pta_ref"), str(workload))
        hip_answer = run(str(root / "build/pta_hip_solver"), str(workload))
        if hip_answer != answer:
            raise RuntimeError(f"{name}: HIP answer differs from CPU reference")
        report["cases"][name] = {
            "inputs": [{"path": str(path.relative_to(root)),
                        "sha256": digest(path), "flags": list(flags)}
                       for path, flags in sources],
            "bitcode_sha256": digest(bitcode),
            "workload_sha256": digest(workload),
            "graph": graph_stats(workload, answer),
            "cpu_and_hip_baselines": bench(
                workload, root / "build/pta_hip_bench", args.repetitions),
            "representation": representation_bench(root, workload,
                                                     args.repetitions),
            "cpu_hip_equal": True,
            "repeat_export_equal": True,
        }
        print(f"{name}: {report['cases'][name]['graph']['vars']} nodes, "
              f"max set {report['cases'][name]['graph']['max_set']}",
              flush=True)
    path = output / "report.json"
    path.write_text(json.dumps(report, indent=2) + "\n")
    print(f"wrote {path}")


if __name__ == "__main__":
    main()
