#!/usr/bin/env python3
"""Freeze upstream C executables and audit the current SVF export boundary.

The candidate list is fixed in this file. This script intentionally does not
time any solver, so later scheduling decisions cannot select by these results.
"""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess

from corpus import graph_stats, run
from real_corpus import CLANG_FLAGS, SOURCES, pin_source


# These are complete upstream executables, including their original main().
# No source is edited and no external-call stubs are supplied.
CASES = {
    "tiny-aes-upstream-test": {
        "project": "tiny-aes-c",
        "sources": ("aes.c", "test.c"),
        "flags": ("-DECB=1", "-DCBC=1", "-DCTR=1"),
    },
    "heatshrink-cli": {
        "project": "heatshrink",
        "sources": ("heatshrink_encoder.c", "heatshrink_decoder.c", "heatshrink.c"),
        "flags": ("-DHEATSHRINK_DYNAMIC_ALLOC=1",),
    },
    "heatshrink-static-tests": {
        "project": "heatshrink",
        "sources": ("heatshrink_encoder.c", "heatshrink_decoder.c",
                    "test_heatshrink_static.c"),
        "flags": ("-DHEATSHRINK_DYNAMIC_ALLOC=0",),
    },
    "heatshrink-dynamic-tests": {
        "project": "heatshrink",
        "sources": ("heatshrink_encoder.c", "heatshrink_decoder.c",
                    "test_heatshrink_dynamic.c"),
        "flags": ("-DHEATSHRINK_DYNAMIC_ALLOC=1",),
    },
}


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def attempt(*args):
    return subprocess.run(args, capture_output=True, text=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path,
                        default=Path(__file__).resolve().parents[2])
    args = parser.parse_args()
    root = args.root.resolve()
    output = root / "build/full-program-corpus"
    output.mkdir(parents=True, exist_ok=True)
    checkouts = {"tiny-aes-c": root / "build/real-tiny-aes",
                 "heatshrink": root / "build/real-heatshrink"}
    for project, checkout in checkouts.items():
        pin_source(checkout, *SOURCES[project])
    report = {
        "kind": "predeclared, unmodified upstream C executables",
        "purpose": "exporter eligibility and graph characterization; no timing",
        "sources": {project: {"url": SOURCES[project][0],
                              "revision": SOURCES[project][1]}
                    for project in checkouts},
        "clang_flags": list(CLANG_FLAGS),
        "cases": {},
    }
    exporter = root / "build/svf-export/pta_svf_export"
    for name, spec in CASES.items():
        checkout = checkouts[spec["project"]]
        record = {"project": spec["project"], "flags": list(spec["flags"]),
                  "inputs": []}
        report["cases"][name] = record
        parts = []
        for index, relative in enumerate(spec["sources"]):
            source = checkout / relative
            part = output / f"{name}-{index}.bc"
            record["inputs"].append({"path": f"{spec['project']}/{relative}",
                                     "sha256": sha256(source)})
            result = attempt("clang", *CLANG_FLAGS, *spec["flags"],
                             str(source), "-o", str(part))
            if result.returncode:
                record.update(status="compile_rejected",
                              reason=result.stderr.strip().splitlines()[-1])
                break
            parts.append(part)
        if "status" in record:
            print(f"{name}: {record['status']}: {record['reason']}", flush=True)
            continue
        linked = output / f"{name}.bc"
        result = attempt("llvm-link", *(str(part) for part in parts),
                         "-o", str(linked))
        if result.returncode:
            record.update(status="link_rejected",
                          reason=result.stderr.strip().splitlines()[-1])
            print(f"{name}: {record['status']}: {record['reason']}", flush=True)
            continue
        record["bitcode_sha256"] = sha256(linked)
        symbols = run("llvm-nm", "--undefined-only", str(linked))
        record["undefined_symbols"] = sorted(
            line.split()[-1] for line in symbols.splitlines()
            if line.split() and "U" in line.split()[:-1])
        workload = output / f"{name}.pta"
        result = attempt(str(exporter), str(linked), str(workload))
        if result.returncode:
            record.update(status="export_rejected",
                          reason=result.stderr.strip().splitlines()[-1])
            workload.unlink(missing_ok=True)
            print(f"{name}: {record['status']}: {record['reason']}", flush=True)
            continue
        repeated = output / f"{name}.repeat.pta"
        run(str(exporter), str(linked), str(repeated))
        if workload.read_bytes() != repeated.read_bytes():
            raise RuntimeError(f"{name}: nondeterministic export")
        repeated.unlink()
        answer = run(str(root / "build/pta_ref"), str(workload))
        if run(str(root / "build/pta_hip_solver"), str(workload)) != answer:
            raise RuntimeError(f"{name}: HIP answer differs from CPU reference")
        record.update(status="accepted", workload_sha256=sha256(workload),
                      graph=graph_stats(workload, answer),
                      cpu_hip_equal=True, repeat_export_equal=True)
        print(f"{name}: accepted, {record['graph']['vars']} nodes", flush=True)
    path = output / "report.json"
    path.write_text(json.dumps(report, indent=2) + "\n")
    print(f"wrote {path}")


if __name__ == "__main__":
    main()
