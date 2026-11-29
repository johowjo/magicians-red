#!/usr/bin/env python3
"""Check both exact solvers against a published program's saved answer."""

import argparse
import json
import re
import subprocess
from pathlib import Path


FIELDS = re.compile(r"\b([a-z_]+)=([0-9.]+)")


def run(command, timeout):
    result = subprocess.run(command, capture_output=True, text=True,
                            timeout=timeout, check=True)
    return result.stdout + result.stderr


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("program")
    parser.add_argument("directory", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--build", type=Path, default=Path("build"))
    parser.add_argument("--timeout", type=int, default=120)
    args = parser.parse_args()
    graph = args.directory / f"{args.program}-hcd-exact.txt"
    answer = args.directory / "input" / f"{args.program}_correct_soln_001.txt.gz"
    checker = Path("tools/svf/check_original_solution.py")
    report = {"program": args.program, "graph": str(graph),
              "answer": str(answer), "timeout_seconds_per_step": args.timeout}
    for name, binary in (("cpu", "pta_original_exact"),
                         ("hip", "pta_original_exact_hip")):
        solution = args.directory / f"{args.program}-hcd-{name}-validated.txt"
        print(f"{args.program} {name}: solve", flush=True)
        raw = run([str(args.build / binary), str(graph), str(solution)], args.timeout)
        fields = dict(FIELDS.findall(raw))
        print(f"{args.program} {name}: compare saved answer", flush=True)
        comparison = run(["python3", str(checker), str(solution), str(answer)],
                         args.timeout)
        report[name] = {"solve_ms": float(fields["solve_ms"]),
                        "facts": int(fields["facts"]),
                        "comparison": comparison.strip()}
        print(f"{args.program} {name}: {comparison.strip()}", flush=True)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
