#!/usr/bin/env python3
"""Compare an exact raw-graph solve to the archive's grouped solution."""

import argparse
import gzip
import re
from pathlib import Path


GROUP = re.compile(r"\[([\d, ]*)\] => \[([\d, ]*)\]")


def ids(text):
    return tuple(int(item) for item in text.split(", ") if item)


def check(ours_path, archived_path):
    with ours_path.open() as source:
        variables = int(next(source))
    expected_by_var = [None] * variables
    mismatches = []
    mismatch_count = 0
    extra_count = 0
    missing_count = 0
    with gzip.open(archived_path, "rt") as source:
        if int(next(source)) != variables:
            raise ValueError("archive solution has a different variable count")
        for line in source:
            match = GROUP.fullmatch(line.strip())
            if not match:
                raise ValueError("invalid archive solution group")
            members, expected = ids(match[1]), ids(match[2])
            for var in members:
                if var >= variables or expected_by_var[var] is not None:
                    raise ValueError("duplicate or invalid solution variable")
                expected_by_var[var] = expected
    if any(value is None for value in expected_by_var):
        raise ValueError("archive solution does not cover all variables")
    with ours_path.open() as source:
        next(source)
        count = 0
        for var, line in enumerate(source):
            if var >= variables:
                raise ValueError("solver output has extra rows")
            head, sep, values = line.partition(":")
            if not sep or int(head) != var:
                raise ValueError("invalid solver output")
            ours = tuple(int(value) for value in values.split())
            expected = expected_by_var[var]
            count += 1
            if ours != expected:
                mismatch_count += 1
                extra_count += bool(set(ours) - set(expected))
                missing_count += bool(set(expected) - set(ours))
                if len(mismatches) < 10:
                    mismatches.append((var, len(ours), len(expected),
                                       ours[:8], expected[:8]))
    if count != variables:
        raise ValueError("solver output is incomplete")
    print(f"compared={count} mismatches={mismatch_count} "
          f"variables_with_extra_facts={extra_count} "
          f"variables_with_missing_facts={missing_count}")
    for mismatch in mismatches:
        print("mismatch", mismatch)
    return mismatch_count == 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("ours", type=Path)
    parser.add_argument("archived", type=Path)
    args = parser.parse_args()
    raise SystemExit(0 if check(args.ours, args.archived) else 1)


if __name__ == "__main__":
    main()
