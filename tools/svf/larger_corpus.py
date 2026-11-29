#!/usr/bin/env python3
"""Screen six fixed, unmodified upstream C test executables."""

import hashlib
import json
from pathlib import Path
import subprocess

from corpus import graph_stats, run
from real_corpus import CLANG_FLAGS, pin_source


SOURCES = {
    "uthash": ("https://github.com/troydhanson/uthash.git",
               "a49bed0b4abb7dff16c73906dcdc8a9718d582d2"),
    "cjson": ("https://github.com/DaveGamble/cJSON.git",
              "6d9f2443ab071f86e5d9b43025a40929ec41c46c"),
    "parson": ("https://github.com/kgabis/parson.git",
               "ec53fb6528b45811df9db0db22cab96a94a96a11"),
}
CASES = {
    "cjson-test": ("cjson", ("test.c", "cJSON.c"), ("cJSON.h",)),
    "parson-tests": ("parson", ("tests.c", "parson.c"), ("parson.h",)),
    "uthash-test86": ("uthash", ("tests/test86.c",), ("src/utlist.h",)),
    "uthash-test92": ("uthash", ("tests/test92.c",), ("src/uthash.h",)),
    "uthash-test25": ("uthash", ("tests/test25.c",), ("src/utlist.h",)),
    "uthash-test43": ("uthash", ("tests/test43.c",), ("src/utarray.h",)),
}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def attempt(*args):
    return subprocess.run(args, capture_output=True, text=True)


def main():
    root = Path(__file__).resolve().parents[2]
    output = root / "build/full-program-corpus"
    output.mkdir(parents=True, exist_ok=True)
    checkouts = {name: root / "build" / ("real-" + name)
                 for name in SOURCES}
    for name, checkout in checkouts.items():
        pin_source(checkout, *SOURCES[name])
    report = {
        "kind": "six fixed, unmodified upstream C test executables",
        "purpose": "export eligibility and graph characterization; timings separate",
        "sources": {name: {"url": url, "revision": revision}
                    for name, (url, revision) in SOURCES.items()},
        "clang_flags": list(CLANG_FLAGS),
        "cases": {},
    }
    exporter = root / "build/svf-export/pta_svf_export"
    for name, (project, sources, headers) in CASES.items():
        checkout = checkouts[project]
        flags = (["-I", str(checkout / "src")] if project == "uthash"
                 else [])
        record = {
            "project": project,
            "inputs": [{"path": relative, "sha256": digest(checkout / relative)}
                       for relative in (*sources, *headers)],
            "extra_flags": flags,
        }
        report["cases"][name] = record
        parts = []
        for index, relative in enumerate(sources):
            part = output / f"{name}-{index}.bc"
            result = attempt("clang", *CLANG_FLAGS, *flags,
                             str(checkout / relative), "-o", str(part))
            if result.returncode:
                record.update(status="compile_rejected",
                              reason=result.stderr.strip().splitlines()[-1])
                break
            parts.append(part)
        if "status" in record:
            continue
        linked = output / f"{name}.bc"
        result = attempt("llvm-link", *(str(part) for part in parts),
                         "-o", str(linked))
        if result.returncode:
            record.update(status="link_rejected",
                          reason=result.stderr.strip().splitlines()[-1])
            continue
        record["bitcode_sha256"] = digest(linked)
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
        else:
            repeated = output / f"{name}.repeat.pta"
            run(str(exporter), str(linked), str(repeated))
            if workload.read_bytes() != repeated.read_bytes():
                raise RuntimeError(f"{name}: nondeterministic export")
            repeated.unlink()
            answer = run(str(root / "build/pta_ref"), str(workload))
            if run(str(root / "build/pta_hip_solver"), str(workload)) != answer:
                raise RuntimeError(f"{name}: CPU/HIP answer mismatch")
            record.update(status="accepted", workload_sha256=digest(workload),
                          graph=graph_stats(workload, answer),
                          repeat_export_equal=True, cpu_hip_equal=True)
        print(f"{name}: {record['status']}: "
              f"{record.get('reason', record.get('graph', {}).get('vars', ''))}",
              flush=True)
    path = root / "benchmarks/results/larger-upstream-eligibility-gfx1200.json"
    path.write_text(json.dumps(report, indent=2) + "\n")
    print(f"wrote {path}")


if __name__ == "__main__":
    main()
