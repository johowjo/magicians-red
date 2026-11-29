#!/usr/bin/env python3
"""Screen archived graphs before allocating dense exact-solver bitsets."""

import argparse
import gzip
import json
from pathlib import Path


def header(path, lines):
    with gzip.open(path, "rt") as source:
        values = []
        for line in source:
            line = line.split("#", 1)[0].strip()
            if line:
                values.append([int(value) for value in line.replace(",", " ").split()])
                if len(values) == lines:
                    return values
    raise ValueError(f"truncated header: {path}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    report = []
    for nodes in sorted(args.input.glob("*_nodes.txt.gz")):
        program = nodes.name.removesuffix("_nodes.txt.gz")
        (variables,), (last_object,), _ = header(nodes, 3)
        objects = last_object + 1
        (addr, copy, load, store, gep) = header(
            args.input / f"{program}_constraints_after_hcd.txt.gz", 1)[0]
        matrix_bytes = variables * ((objects + 63) // 64) * 8
        report.append({
            "program": program,
            "variables": variables,
            "objects": objects,
            "post_hcd_constraints": addr + copy + load + store + gep,
            "address": addr,
            "copy": copy,
            "load": load,
            "store": store,
            "gep": gep,
            "two_dense_matrices_bytes": 2 * matrix_bytes,
            "saved_answer_gzip_bytes": (
                args.input / f"{program}_correct_soln_001.txt.gz").stat().st_size,
        })
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n")
    for item in report:
        print(f"{item['program']:8} vars={item['variables']:>8} "
              f"objects={item['objects']:>8} "
              f"rules={item['post_hcd_constraints']:>8} "
              f"HIP-matrices={item['two_dense_matrices_bytes'] / 2**30:>6.2f} GiB")


if __name__ == "__main__":
    main()
