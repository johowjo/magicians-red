#!/usr/bin/env python3
"""Translate an archived raw graph without dropping any field offsets."""

import argparse
from pathlib import Path
from convert_original_graph import rows


def prepare(nodes_path, constraints_path, output_path, hcd_path=None):
    node_rows = rows(nodes_path)
    (variables,), (last_object,), (last_function,) = (
        next(node_rows), next(node_rows), next(node_rows))
    if not (0 <= last_object < variables and 0 <= last_function < variables):
        raise ValueError("invalid node header")
    sizes = []
    for expected, record in enumerate(node_rows):
        if len(record) != 3 or record[0] != expected:
            raise ValueError("node IDs are not consecutive")
        if expected <= last_object:
            sizes.append(record[1])
    if expected + 1 != variables:
        raise ValueError("node count mismatch")
    constraint_rows = rows(constraints_path)
    counts = next(constraint_rows)
    if len(counts) != 5:
        raise ValueError("invalid constraint header")
    output_path.parent.mkdir(parents=True, exist_ok=True)
    seen = [0] * 5
    with output_path.open("w") as out:
        version = "original-hcd-v1" if hcd_path else "original-v1"
        out.write(f"{version} {variables} {last_object + 1}\n")
        out.write(" ".join(map(str, sizes)) + "\n")
        for record in constraint_rows:
            if len(record) != 5:
                raise ValueError("invalid constraint row")
            _, src, dst, kind, offset = record
            if not (0 <= src < variables and 0 <= dst < variables and
                    0 <= kind < 5 and offset >= 0):
                raise ValueError("constraint out of range")
            if kind == 0 and (src > last_object or offset):
                raise ValueError("invalid address constraint")
            seen[kind] += 1
            out.write(f"{kind} {src} {dst} {offset}\n")
        if hcd_path is not None:
            hcd_rows = rows(hcd_path)
            (initial_count,) = next(hcd_rows)
            for _ in range(initial_count):
                nonrep, rep = next(hcd_rows)
                out.write(f"5 {nonrep} {rep} 0\n")
            key_count, value_count = next(hcd_rows)
            keys = set()
            for _ in range(value_count):
                y, x = next(hcd_rows)
                keys.add(y)
                out.write(f"6 {x} {y} 0\n")
            if len(keys) != key_count:
                raise ValueError("HCD key count mismatch")
            try:
                next(hcd_rows)
            except StopIteration:
                pass
            else:
                raise ValueError("unexpected HCD rows")
    if tuple(seen) != counts:
        raise ValueError("constraint counts differ from header")
    return dict(zip(("addr", "copy", "load", "store", "gep"), seen))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("nodes", type=Path)
    parser.add_argument("constraints", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--hcd", type=Path)
    args = parser.parse_args()
    print(prepare(args.nodes, args.constraints, args.output, args.hcd))


if __name__ == "__main__":
    main()
