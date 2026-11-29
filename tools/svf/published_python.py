#!/usr/bin/env python3
"""Attempt an audited full-program export of Python from the GPU PTA papers."""

import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys


URL = "https://github.com/python/cpython.git"
TAG = "v2.7.3"
REVISION = "e95a8f6ff1830bcd59e149b52174a82276fed0f3"
COMPAT_CFLAGS = "-O0 -Wno-error=implicit-int -Wno-error=implicit-function-declaration"


def run(*args, cwd=None, env=None):
    return subprocess.run(args, cwd=cwd, env=env, capture_output=True,
                          text=True)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    root = Path(__file__).resolve().parents[2]
    checkout = root / "build/published-python"
    output = root / "build/published-python-bitcode"
    output.mkdir(parents=True, exist_ok=True)
    report_path = root / "benchmarks/results/published-python-eligibility.json"
    report = {"program": "Python", "source_url": URL, "tag": TAG,
              "revision": REVISION, "configure": ["--disable-shared"],
              "compat_cflags": COMPAT_CFLAGS,
              "build": "make -j8 -o Include/Python-ast.h -o Python/Python-ast.c python",
              "status": "started"}

    def save():
        report_path.write_text(json.dumps(report, indent=2) + "\n")

    if not (checkout / ".git").exists():
        result = run("git", "clone", "--depth", "1", "--branch", TAG,
                     URL, str(checkout))
        if result.returncode:
            report.update(status="fetch_failed", reason=result.stderr.strip())
            save()
            return
    actual = run("git", "-C", str(checkout), "rev-parse", "HEAD")
    if actual.returncode or actual.stdout.strip() != REVISION:
        raise RuntimeError("Python source does not match the pinned revision")
    database = checkout / "compile_commands.json"
    native = checkout / "python"
    if not database.exists() or not native.exists():
        configured = run("./configure", "--disable-shared", cwd=checkout,
                         env={**os.environ, "CC": "clang",
                              "CFLAGS": COMPAT_CFLAGS})
        (output / "configure.log").write_text(
            configured.stdout + configured.stderr)
        if configured.returncode:
            report.update(status="configure_failed",
                          reason=(configured.stdout + configured.stderr).splitlines()[-1])
            save()
            return
        built = run("bear", "--output", str(database), "--", "make", "-j8",
                    "-o", "Include/Python-ast.h", "-o", "Python/Python-ast.c",
                    "python", cwd=checkout)
        (output / "build.log").write_text(built.stdout + built.stderr)
        if built.returncode:
            report.update(status="native_build_failed",
                          reason=(built.stdout + built.stderr).splitlines()[-1])
            save()
            return
    smoke = run(str(native), "-V")
    if smoke.returncode:
        raise RuntimeError("native Python -V failed")
    report["native_smoke"] = (smoke.stdout + smoke.stderr).strip()
    commands = json.loads(database.read_text())
    archive = run("ar", "t", str(checkout / "libpython2.7.a"))
    if archive.returncode:
        raise RuntimeError(archive.stderr)
    object_names = archive.stdout.splitlines() + ["python.o"]
    by_name = {Path(entry["output"]).name: entry for entry in commands}
    if len(by_name) != len(commands) or any(name not in by_name
                                             for name in object_names):
        raise RuntimeError("ambiguous or missing interpreter object command")
    report["translation_units"] = len(object_names)
    parts = []
    for name in object_names:
        entry = by_name[name]
        part = output / (name + ".bc")
        args = entry["arguments"]
        output_index = args.index("-o")
        args = args[:output_index] + args[output_index + 2:]
        result = run(*args, "-emit-llvm", "-fno-discard-value-names",
                     "-O0", "-o", str(part), cwd=entry["directory"])
        if result.returncode:
            report.update(status="bitcode_compile_failed", unit=name,
                          reason=result.stderr.strip().splitlines()[-1])
            save()
            return
        parts.append(part)
    linked = output / "python.bc"
    result = run("llvm-link", *(str(part) for part in parts), "-o", str(linked))
    if result.returncode:
        report.update(status="bitcode_link_failed",
                      reason=result.stderr.strip().splitlines()[-1])
        save()
        return
    report.update(bitcode_sha256=digest(linked),
                  linked_bitcode_bytes=linked.stat().st_size)
    symbols = run("llvm-nm", "--undefined-only", str(linked))
    report["undefined_symbols"] = sorted(
        line.split()[-1] for line in symbols.stdout.splitlines()
        if line.split() and "U" in line.split()[:-1])
    reachable = output / "python-reachable.bc"
    optimized = run("opt", "-passes=internalize,globaldce",
                    "-internalize-public-api-list=main", str(linked),
                    "-o", str(reachable))
    if optimized.returncode:
        raise RuntimeError(optimized.stderr)
    report["reachable_bitcode_sha256"] = digest(reachable)
    report["reachable_bitcode_bytes"] = reachable.stat().st_size
    report["export_attempts"] = {}
    accepted_workload = None
    exporter = root / "build/svf-export/pta_svf_export"
    summarizer = root / "tools/svf/summarize_audit.py"
    for label, bitcode in (("linked", linked), ("reachable_from_main", reachable)):
        audit = output / (label + "-audit.tsv")
        audited = run(str(exporter), "--audit", str(bitcode), str(audit))
        if audited.returncode:
            raise RuntimeError(audited.stderr)
        suffix = "-linked" if label == "linked" else ""
        summary = root / ("benchmarks/results/published-python" + suffix +
                          "-blockers.json")
        summarized = run(sys.executable, str(summarizer), "Python", str(bitcode),
                         str(audit), str(summary), "--scope", label)
        if summarized.returncode:
            raise RuntimeError(summarized.stderr)
        workload = output / (label + ".pta")
        exported = run(str(exporter), str(bitcode), str(workload))
        if exported.returncode:
            report["export_attempts"][label] = {
                "status": "rejected",
                "reason": (exported.stderr or exported.stdout).strip().splitlines()[-1]}
            workload.unlink(missing_ok=True)
        else:
            report["export_attempts"][label] = {
                "status": "accepted", "workload_sha256": digest(workload)}
            if accepted_workload is None:
                accepted_workload = workload
    if accepted_workload is None:
        report["status"] = "export_rejected"
        save()
        print("Python export rejected on both full and reachable modules")
        return
    workload = accepted_workload
    report.update(status="accepted", workload_sha256=digest(workload))
    reference = run(str(root / "build/pta_ref"), str(workload))
    hip = run(str(root / "build/pta_hip_solver"), str(workload))
    if reference.returncode or hip.returncode or reference.stdout != hip.stdout:
        report.update(status="answer_mismatch")
    else:
        report["cpu_hip_equal"] = True
    save()
    print(f"Python: {report['status']}")


if __name__ == "__main__":
    main()
