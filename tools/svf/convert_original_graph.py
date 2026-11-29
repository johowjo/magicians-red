#!/usr/bin/env python3
"""Project an original andersengpu constraint graph into field-insensitive pta-v1."""

import argparse
import gzip
import hashlib
import json
from pathlib import Path


KINDS = ("addr", "copy", "load", "store", "gep")


def rows(path):
    with gzip.open(path, "rt") as source:
        for line in source:
            line = line.strip()
            if line and not line.startswith("#"):
                yield tuple(int(part) for part in line.split(","))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def convert(nodes_path, constraints_path, output_path):
    node_rows = rows(nodes_path)
    (variables,), (last_object,), (last_function,) = (
        next(node_rows), next(node_rows), next(node_rows))
    if not (0 <= last_object < variables and 0 <= last_function < variables):
        raise ValueError("invalid original graph node header")
    sizes = [None] * (last_object + 1)
    for expected, record in enumerate(node_rows):
        if len(record) != 3 or record[0] != expected:
            raise ValueError("missing or out-of-order original node")
        if expected <= last_object:
            sizes[expected] = record[1]
    if expected + 1 != variables:
        raise ValueError("original node count mismatch")

    bases = [0] * (last_object + 1)
    roots = []
    index = 0
    while index <= last_object:
        size = sizes[index]
        if size == 0:
            if index != 0 and index != 2:
                raise ValueError(f"unexpected zero-size object node {index}")
            size = 1
        if size < 1 or index + size > last_object + 1:
            raise ValueError(f"invalid object extent at {index}")
        roots.append(index)
        for field in range(index, index + size):
            # A field can itself begin a nested object extent. Its range must
            # remain inside the root extent being collapsed.
            if field > index and sizes[field] > index + size - field:
                raise ValueError(f"nested field extent escapes root at {field}")
            bases[field] = index
        index += size
    object_ids = {root: number for number, root in enumerate(roots)}

    constraint_rows = rows(constraints_path)
    header = next(constraint_rows)
    if len(header) != 5 or min(header) < 0:
        raise ValueError("invalid original constraint header")
    counts = [0] * 5
    projected = [set() for _ in KINDS]
    for record in constraint_rows:
        if len(record) != 5:
            raise ValueError("invalid original constraint row")
        _, src, dst, kind, offset = record
        if not (0 <= src < variables and 0 <= dst < variables and
                0 <= kind < 5 and offset >= 0):
            raise ValueError("out-of-range original constraint")
        counts[kind] += 1
        if kind == 0:
            if src > last_object:
                raise ValueError("address source is not an object")
            projected[kind].add((dst, object_ids[bases[src]]))
        elif kind == 3:
            projected[kind].add((bases[dst] if dst <= last_object else dst,
                                 bases[src] if src <= last_object else src))
        else:
            projected[kind].add((bases[src] if src <= last_object else src,
                                 bases[dst] if dst <= last_object else dst))
    if tuple(counts) != header:
        raise ValueError(f"constraint counts {counts} do not match {header}")

    output_path.parent.mkdir(parents=True, exist_ok=True)
    with output_path.open("w") as out:
        out.write(f"pta-v1\nvars {variables}\nobjects {len(roots)}\n")
        for number, root in enumerate(roots):
            out.write(f"location {number} {root}\n")
        out.write("# Original andersengpu graph, field-insensitive projection.\n")
        out.write("# GEP becomes copy; field offsets on load/store are dropped.\n")
        for kind, name in enumerate(KINDS):
            mapped = "copy" if name == "gep" else name
            for left, right in sorted(projected[kind]):
                out.write(f"{mapped} {left} {right}\n")
    return {
        "nodes_sha256": digest(nodes_path),
        "constraints_sha256": digest(constraints_path),
        "workload_sha256": digest(output_path),
        "variables": variables,
        "original_object_nodes": last_object + 1,
        "projected_objects": len(roots),
        "original_counts": dict(zip(KINDS, counts)),
        "projected_unique_counts": dict(zip(KINDS, map(len, projected))),
        "semantics": "field-insensitive projection; not the original published answer",
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("nodes", type=Path)
    parser.add_argument("constraints", type=Path)
    parser.add_argument("workload", type=Path)
    parser.add_argument("report", type=Path)
    args = parser.parse_args()
    report = convert(args.nodes, args.constraints, args.workload)
    args.report.parent.mkdir(parents=True, exist_ok=True)
    args.report.write_text(json.dumps(report, indent=2) + "\n")
    print(f"converted {report['variables']} variables and "
          f"{report['projected_objects']} field-collapsed objects")


if __name__ == "__main__":
    main()
