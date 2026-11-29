#!/usr/bin/env python3
"""Attempt an audited full-program export of Vim from the GPU PTA papers."""

import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys


URL = "https://github.com/vim/vim.git"
TAG = "v7.3"
REVISION = "7f03644116399ebcf036ef7ea9f62391a948ff54"
CONFIGURE = ("--srcdir=.", "--cache-file=/dev/null",
             "--with-features=normal", "--disable-gui", "--without-x",
             "--disable-nls")
COMPAT_CFLAGS = "-O0 -Wno-error=implicit-int -Wno-error=implicit-function-declaration"


def run(*args, cwd=None, env=None):
    return subprocess.run(args, cwd=cwd, env=env, capture_output=True,
                          text=True)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    root = Path(__file__).resolve().parents[2]
    checkout = root / "build/published-vim"
    output = root / "build/published-vim-bitcode"
    output.mkdir(parents=True, exist_ok=True)
    report_path = root / "benchmarks/results/published-vim-eligibility.json"
    report = {"program": "Vim", "source_url": URL, "tag": TAG,
              "revision": REVISION, "configure": list(CONFIGURE),
              "compat_cflags": COMPAT_CFLAGS, "status": "started"}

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
        raise RuntimeError("Vim source does not match the pinned revision")
    source = checkout / "src"
    database = checkout / "compile_commands.json"
    native = source / "vim"
    if not database.exists() or not native.exists():
        env = {**os.environ, "CFLAGS": COMPAT_CFLAGS}
        configured = run("auto/configure", *CONFIGURE, cwd=source, env=env)
        (output / "configure.log").write_text(
            configured.stdout + configured.stderr)
        if configured.returncode:
            report.update(status="configure_failed",
                          reason=(configured.stdout + configured.stderr).splitlines()[-1])
            save()
            return
        built = run("bear", "--output", str(database), "--", "make",
                    "-j8", "CC=clang", "CFLAGS=" + COMPAT_CFLAGS, "vim",
                    cwd=source)
        (output / "build.log").write_text(built.stdout + built.stderr)
        if built.returncode:
            report.update(status="native_build_failed",
                          reason=(built.stdout + built.stderr).splitlines()[-1])
            save()
            return
    smoke = run(str(native), "--version")
    if smoke.returncode:
        raise RuntimeError("native Vim --version failed")
    report["native_smoke"] = smoke.stdout.splitlines()[0]
    commands = json.loads(database.read_text())
    report["translation_units"] = len(commands)
    parts = []
    for entry in commands:
        filename = Path(entry["file"]).name
        part = output / (filename + ".bc")
        args = entry["arguments"]
        output_index = args.index("-o")
        args = args[:output_index] + args[output_index + 2:]
        result = run(*args, "-emit-llvm", "-fno-discard-value-names",
                     "-o", str(part), cwd=entry["directory"])
        if result.returncode:
            report.update(status="bitcode_compile_failed", unit=filename,
                          reason=result.stderr.strip().splitlines()[-1])
            save()
            return
        parts.append(part)
    linked = output / "vim.bc"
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
    exporter = root / "build/svf-export/pta_svf_export"
    reachable = output / "vim-reachable.bc"
    optimized = run("opt", "-passes=internalize,globaldce",
                    "-internalize-public-api-list=main", str(linked),
                    "-o", str(reachable))
    if optimized.returncode:
        raise RuntimeError(optimized.stderr)
    report["reachable_bitcode_sha256"] = digest(reachable)
    report["reachable_bitcode_bytes"] = reachable.stat().st_size
    report["export_attempts"] = {}
    accepted_workload = None
    summarizer = root / "tools/svf/summarize_audit.py"
    for label, bitcode in (("linked", linked), ("reachable_from_main", reachable)):
        audit = output / (label + "-audit.tsv")
        audited = run(str(exporter), "--audit", str(bitcode), str(audit))
        if audited.returncode:
            raise RuntimeError(audited.stderr)
        suffix = "-linked" if label == "linked" else ""
        summary = root / ("benchmarks/results/published-vim" + suffix +
                          "-blockers.json")
        summarized = run(sys.executable, str(summarizer), "Vim", str(bitcode),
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
        print("Vim export rejected on both full and reachable modules")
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
    print(f"Vim: {report['status']}")


if __name__ == "__main__":
    main()
