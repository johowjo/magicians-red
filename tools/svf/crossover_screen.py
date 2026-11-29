#!/usr/bin/env python3
"""Fixed upstream executable screen for a real-input HIP crossover."""

import csv
import hashlib
import io
import json
from pathlib import Path
import subprocess

from corpus import graph_stats, run
from real_corpus import CLANG_FLAGS, pin_source


SOURCES = {
    "uthash": ("https://github.com/troydhanson/uthash.git",
               "a49bed0b4abb7dff16c73906dcdc8a9718d582d2"),
    "klib": ("https://github.com/attractivechaos/klib.git",
             "97a0fcb790b43b9e5da8994f4671021fec036f19"),
    "cjson": ("https://github.com/DaveGamble/cJSON.git",
              "6d9f2443ab071f86e5d9b43025a40929ec41c46c"),
    "parson": ("https://github.com/kgabis/parson.git",
               "ec53fb6528b45811df9db0db22cab96a94a96a11"),
}
# Fixed by source line count and data-structure coverage before exporter or
# timing outcomes. Each retains the original main() and source files.
UTHASH = (86, 92, 28, 25, 43, 78, 27, 63, 6, 93, 87)
KLIB = ("krmq_test", "khash_test", "kbit_test", "kstring_test",
        "ksort_test", "kavl_test", "kbtree_test", "khash_keith")
CASES = {
    **{f"uthash-test{n}": ("uthash", (f"tests/test{n}.c",))
       for n in UTHASH},
    **{f"klib-{name}": ("klib", (f"test/{name}.c",))
       for name in KLIB},
    "cjson-test": ("cjson", ("test.c", "cJSON.c")),
    "parson-tests": ("parson", ("tests.c", "parson.c")),
}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def attempt(*args):
    return subprocess.run(args, capture_output=True, text=True)


def timing_rows(stdout):
    fields = ("solver", "threads", "repetitions", "parse_median_ms",
              "solve_from_parsed_median_ms", "end_to_end_median_ms")
    solvers = {"reference", "worklist", "parallel", "hip_dense",
               "hip_worklist", "hip_worklist_chunk_indexed"}
    rows = {}
    for values in csv.reader(io.StringIO(stdout)):
        if len(values) == len(fields) and values[0] in solvers:
            row = dict(zip(fields, values))
            rows[row["solver"] + ":" + row["threads"]] = row
    return rows


def main():
    root = Path(__file__).resolve().parents[2]
    output = root / "build/full-program-corpus"
    output.mkdir(parents=True, exist_ok=True)
    checkouts = {name: root / "build" / ("real-" + name)
                 for name in SOURCES}
    for name, checkout in checkouts.items():
        pin_source(checkout, *SOURCES[name])
    report = {
        "kind": "fixed unmodified upstream C executable crossover screen",
        "sources": {name: {"url": url, "revision": revision}
                    for name, (url, revision) in SOURCES.items()},
        "clang_flags": list(CLANG_FLAGS),
        "repetitions": 7,
        "cases": {},
    }
    exporter = root / "build/svf-export/pta_svf_export"
    accepted = []
    for name, (project, sources) in CASES.items():
        checkout = checkouts[project]
        flags = (["-I", str(checkout / "src")] if project == "uthash"
                 else ["-I", str(checkout)] if project == "klib" else [])
        record = {"project": project, "extra_flags": flags,
                  "inputs": [{"path": relative,
                              "sha256": digest(checkout / relative)}
                             for relative in sources]}
        report["cases"][name] = record
        parts = []
        for index, relative in enumerate(sources):
            part = output / f"crossover-{name}-{index}.bc"
            result = attempt("clang", *CLANG_FLAGS, *flags,
                             str(checkout / relative), "-o", str(part))
            if result.returncode:
                record.update(status="compile_rejected",
                              reason=result.stderr.strip().splitlines()[-1])
                break
            parts.append(part)
        if "status" in record:
            print(f"{name}: {record['status']}: {record['reason']}", flush=True)
            continue
        linked = output / f"crossover-{name}.bc"
        result = attempt("llvm-link", *(str(part) for part in parts),
                         "-o", str(linked))
        if result.returncode:
            record.update(status="link_rejected",
                          reason=result.stderr.strip().splitlines()[-1])
            print(f"{name}: {record['status']}: {record['reason']}", flush=True)
            continue
        record["bitcode_sha256"] = digest(linked)
        symbols = run("llvm-nm", "--undefined-only", str(linked))
        record["undefined_symbols"] = sorted(
            line.split()[-1] for line in symbols.splitlines()
            if line.split() and "U" in line.split()[:-1])
        workload = output / f"crossover-{name}.pta"
        result = attempt(str(exporter), str(linked), str(workload))
        if result.returncode:
            record.update(status="export_rejected",
                          reason=result.stderr.strip().splitlines()[-1])
            workload.unlink(missing_ok=True)
            print(f"{name}: {record['status']}: {record['reason']}", flush=True)
            continue
        repeated = output / f"crossover-{name}.repeat.pta"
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
        accepted.append((name, workload))
        print(f"{name}: accepted: {record['graph']['vars']} nodes", flush=True)
    # Membership is frozen and export outcomes are recorded before timing.
    for name, workload in accepted:
        result = attempt(str(root / "build/pta_hip_bench"), str(workload),
                         "7", "4")
        if result.returncode:
            report["cases"][name]["benchmark_error"] = result.stderr.strip()
            print(f"{name}: benchmark error", flush=True)
            continue
        rows = timing_rows(result.stdout)
        record = report["cases"][name]
        record["timing"] = rows
        cpu = min(float(rows[key]["solve_from_parsed_median_ms"])
                  for key in ("reference:1", "worklist:1"))
        hip = float(rows["hip_worklist:0"]["solve_from_parsed_median_ms"])
        record["hip_over_fastest_sequential_cpu"] = hip / cpu
        print(f"{name}: CPU {cpu:.3f} ms, HIP {hip:.3f} ms, "
              f"ratio {hip / cpu:.2f}", flush=True)
    path = root / "benchmarks/results/crossover-screen-gfx1200.json"
    path.write_text(json.dumps(report, indent=2) + "\n")
    print(f"wrote {path}")


if __name__ == "__main__":
    main()
