#!/usr/bin/env python3
"""Summarize strict exporter audit sites for a pinned bitcode module."""

import argparse
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import re


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def category(reason):
    if reason.startswith("unsupported external or intrinsic call to "):
        return "external_or_intrinsic_call"
    if reason.startswith("unsupported pointer cast constant expression"):
        return "constant_pointer_cast"
    if reason.startswith("unsupported indirect call"):
        return "indirect_call"
    if reason.startswith("unsupported pointer arithmetic or cast"):
        return "instruction_pointer_cast"
    if "pointer-bearing or unproven storage" in reason:
        return "unproven_byte_destination"
    return "other"


def normalized(reason):
    if reason.startswith("unsupported pointer cast constant expression:"):
        return re.sub(r"\s*\(.*", "", reason)
    return reason


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("program")
    parser.add_argument("bitcode", type=Path)
    parser.add_argument("audit_tsv", type=Path)
    parser.add_argument("output_json", type=Path)
    parser.add_argument("--scope", default="reachable_from_main")
    args = parser.parse_args()

    rows = []
    for line in args.audit_tsv.read_text().splitlines():
        scope, reason = line.split("\t", 1)
        rows.append((scope, reason))
    categories = Counter(category(reason) for _, reason in rows)
    reasons = Counter(normalized(reason) for _, reason in rows)
    examples = defaultdict(list)
    for scope, reason in rows:
        key = normalized(reason)
        if scope not in examples[key] and len(examples[key]) < 5:
            examples[key].append(scope)
    report = {
        "program": args.program,
        "bitcode_sha256": sha256(args.bitcode),
        "audit_sha256": sha256(args.audit_tsv),
        "scope": args.scope,
        "limitations": [
            "Counts are unsupported IR sites, not unique source operations.",
            "Each initializer or instruction operand reports at most its first nested constant-cast rejection.",
            "Audit does not build the SVF constraint graph or validate pta-v1 export."],
        "total_unsupported_sites": len(rows),
        "scopes_with_issues": len({scope for scope, _ in rows}),
        "categories": dict(sorted(categories.items())),
        "top_reasons": [
            {"reason": reason, "sites": count, "sample_scopes": examples[reason]}
            for reason, count in reasons.most_common(30)],
    }
    args.output_json.write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
