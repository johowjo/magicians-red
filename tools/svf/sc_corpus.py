#!/usr/bin/env python3
"""Audit unmodified test executables from a pinned sc release."""

import hashlib
import json
from pathlib import Path
import subprocess

from corpus import graph_stats, run
from real_corpus import CLANG_FLAGS, pin_source


URL = "https://github.com/tezc/sc.git"
REVISION = "0dc5fdf84983efa14d79e759249f74b89363ccb5"
CASES = (
    "map", "buffer", "string", "ini", "uri", "heap", "disjoint",
    "queue", "array", "linked-list", "option", "crc32", "sc", "time",
    "condition", "socket", "memory-map", "mutex", "timer", "signal",
    "thread", "logger", "map-example",
)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def attempt(*args):
    return subprocess.run(args, capture_output=True, text=True)


def main():
    root = Path(__file__).resolve().parents[2]
    checkout = root / "build/real-sc"
    output = root / "build/full-program-corpus"
    output.mkdir(parents=True, exist_ok=True)
    pin_source(checkout, URL, REVISION)
    report = {
        "kind": "unmodified upstream sc test executables",
        "source": {"url": URL, "revision": REVISION},
        "clang_flags": list(CLANG_FLAGS),
        "cases": {},
    }
    exporter = root / "build/svf-export/pta_svf_export"
    for case in CASES:
        folder = checkout / ("map" if case == "map-example" else case)
        tests = ([folder / "map_example.c"] if case == "map-example"
                 else sorted(folder.glob("*_test.c")))
        libraries = sorted(folder.glob("sc_*.c"))
        record = {"sources": [], "flags": []}
        report["cases"][case] = record
        if len(tests) != 1:
            record.update(status="source_rejected", reason="expected one test source")
            continue
        if case in ("map", "map-example"):
            record["flags"] = ["-DSC_MAP_MAX=140000ul"]
        parts = []
        for index, source in enumerate((tests[0], *libraries)):
            part = output / f"sc-{case}-{index}.bc"
            record["sources"].append({
                "path": str(source.relative_to(checkout)),
                "sha256": digest(source),
            })
            result = attempt("clang", *CLANG_FLAGS, *record["flags"],
                             str(source), "-o", str(part))
            if result.returncode:
                record.update(status="compile_rejected",
                              reason=result.stderr.strip().splitlines()[-1])
                break
            parts.append(part)
        if "status" in record:
            continue
        linked = output / f"sc-{case}.bc"
        result = attempt("llvm-link", *(str(part) for part in parts),
                         "-o", str(linked))
        if result.returncode:
            record.update(status="link_rejected",
                          reason=result.stderr.strip().splitlines()[-1])
            continue
        record["linked_bitcode_sha256"] = digest(linked)
        if case == "map-example":
            pruned = output / "sc-map-example-pruned.bc"
            run("opt", "-passes=internalize,globaldce",
                "-internalize-public-api-list=main", str(linked),
                "-o", str(pruned))
            record["preprocessing"] = (
                "opt -passes=internalize,globaldce "
                "-internalize-public-api-list=main")
            linked = pruned
        record["bitcode_sha256"] = digest(linked)
        symbols = run("llvm-nm", "--undefined-only", str(linked))
        record["undefined_symbols"] = sorted(
            line.split()[-1] for line in symbols.splitlines()
            if line.split() and "U" in line.split()[:-1])
        workload = output / f"sc-{case}.pta"
        result = attempt(str(exporter), str(linked), str(workload))
        if result.returncode:
            record.update(status="export_rejected",
                          reason=result.stderr.strip().splitlines()[-1])
            workload.unlink(missing_ok=True)
        else:
            repeated = output / f"sc-{case}.repeat.pta"
            run(str(exporter), str(linked), str(repeated))
            if repeated.read_bytes() != workload.read_bytes():
                raise RuntimeError(f"{case}: nondeterministic export")
            repeated.unlink()
            answer = run(str(root / "build/pta_ref"), str(workload))
            if run(str(root / "build/pta_hip_solver"), str(workload)) != answer:
                raise RuntimeError(f"{case}: CPU/HIP answer mismatch")
            record.update(status="accepted", workload_sha256=digest(workload),
                          graph=graph_stats(workload, answer),
                          repeat_export_equal=True, cpu_hip_equal=True)
        print(f"{case}: {record['status']}: "
              f"{record.get('reason', record.get('graph', {}).get('vars', ''))}",
              flush=True)
    path = root / "benchmarks/results/sc-export-audit-gfx1200.json"
    path.write_text(json.dumps(report, indent=2) + "\n")
    print(f"wrote {path}")


if __name__ == "__main__":
    main()
