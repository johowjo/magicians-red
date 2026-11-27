#!/usr/bin/env python3
"""Rebuild two pinned, self-contained open-source C library workloads."""

import argparse
import json
from pathlib import Path
import subprocess

from corpus import bench, graph_stats, run


SOURCES = {
    "tiny-aes-c": ("https://github.com/kokke/tiny-AES-c.git",
                   "23856752fbd139da0b8ca6e471a13d5bcc99a08d"),
    "heatshrink": ("https://github.com/atomicobject/heatshrink.git",
                   "7d419e1fa4830d0b919b9b6a91fe2fb786cf3280"),
    "svf-test-suite": ("https://github.com/SVF-tools/Test-Suite.git",
                       "2197e8f5a6c7357eb8ed9aa83d097ac5ead96bfa"),
}
CLANG_FLAGS = ("-O0", "-Xclang", "-disable-O0-optnone",
               "-fno-discard-value-names", "-fno-builtin", "-emit-llvm", "-c")


def pin_source(path, url, revision):
    if not (path / ".git").exists():
        run("git", "clone", "--no-checkout", url, str(path))
    try:
        run("git", "-C", str(path), "cat-file", "-e", revision + "^{commit}")
    except subprocess.CalledProcessError:
        run("git", "-C", str(path), "fetch", "origin", revision)
    run("git", "-C", str(path), "checkout", "--quiet", "--detach", revision)
    assert run("git", "-C", str(path), "rev-parse", "HEAD").strip() == revision


def compile_source(source, output, *flags):
    run("clang", *CLANG_FLAGS, *flags, str(source), "-o", str(output))


def extract(root, output, name, bitcode):
    workload = output / (name + ".pta")
    run(str(root / "build/svf-export/pta_svf_export"), str(bitcode), str(workload))
    return workload


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument("--repetitions", type=int, default=7)
    args = parser.parse_args()
    root = args.root.resolve()
    output = root / "build/real-corpus"
    output.mkdir(parents=True, exist_ok=True)
    directories = {"tiny-aes-c": "real-tiny-aes",
                   "heatshrink": "real-heatshrink",
                   "svf-test-suite": "pta-test-suite"}
    for name, (url, revision) in SOURCES.items():
        directory = directories[name]
        pin_source(root / "build" / directory, url, revision)

    aes = root / "build/real-tiny-aes"
    aes_bitcode = output / "aes-ecb.bc"
    compile_source(aes / "aes.c", aes_bitcode,
                   "-DECB=1", "-DCBC=0", "-DCTR=0")
    aes_workload = extract(root, output, "aes-ecb", aes_bitcode)

    heatshrink = root / "build/real-heatshrink"
    parts = []
    for name in ("heatshrink_encoder", "heatshrink_decoder"):
        part = output / (name + ".bc")
        compile_source(heatshrink / (name + ".c"), part,
                       "-DHEATSHRINK_DYNAMIC_ALLOC=0")
        parts.append(part)
    shim = output / "byte-libc.bc"
    compile_source(root / "tools/svf/byte_libc.c", shim)
    heatshrink_bitcode = output / "heatshrink.bc"
    run("llvm-link", *(str(path) for path in (*parts, shim)),
        "-o", str(heatshrink_bitcode))
    heatshrink_workload = extract(root, output, "heatshrink", heatshrink_bitcode)

    linklist_source = root / "build/pta-test-suite/src/complex_tests/test-linklist.c"
    linklist_bitcode = output / "test-linklist.bc"
    compile_source(linklist_source, linklist_bitcode, "-Wno-parentheses",
                   "-Wno-main-return-type")
    linklist_workload = extract(root, output, "test-linklist", linklist_bitcode)

    cases = {}
    hip_solver = root / "build/pta_hip_solver"
    benchmark = root / ("build/pta_hip_bench" if hip_solver.exists()
                        else "build/pta_bench")
    for name, workload in (("aes-ecb", aes_workload),
                           ("heatshrink", heatshrink_workload),
                           ("test-linklist", linklist_workload)):
        answer = run(str(root / "build/pta_ref"), str(workload))
        if hip_solver.exists():
            assert run(str(hip_solver), str(workload)) == answer, name + ": HIP mismatch"
        cases[name] = {"graph": graph_stats(workload, answer),
                       "timing": bench(workload, benchmark, args.repetitions)}
    report = {"sources": {name: {"url": url, "revision": revision}
                          for name, (url, revision) in SOURCES.items()},
              "repetitions": args.repetitions, "cases": cases}
    (output / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
