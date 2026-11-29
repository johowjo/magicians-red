#!/usr/bin/env python3
"""Check exported constraints against small source-level points-to examples."""

import argparse
import gzip
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def run(*args):
    return subprocess.run(args, check=True, capture_output=True, text=True)


def compile_c(clang, source, output):
    run(clang, "-O0", "-Xclang", "-disable-O0-optnone",
        "-fno-discard-value-names", "-fno-builtin", "-emit-llvm", "-c",
        source, "-o", output)


def read_workload(path):
    names, locations, addresses = {}, {}, {}
    for line in path.read_text().splitlines():
        fields = line.split()
        if fields[:2] == ["#", "node"] and len(fields) == 4:
            names[fields[3]] = int(fields[2])
        elif fields and fields[0] == "location":
            locations[int(fields[1])] = int(fields[2])
        elif fields and fields[0] == "addr":
            addresses[int(fields[1])] = int(fields[2])
    return names, locations, addresses


def read_points_to(output):
    return {int(row[1]): set(map(int, row[2:]))
            for line in output.splitlines() if (row := line.split()) and row[0] == "pt"}


def check_svf(wpa, bitcode, workload, result, directory):
    svf_output = directory / (bitcode.stem + ".svf")
    # The exporter runs SVF's preprocessing pass, which changes PAG node IDs.
    # Compare the reference analysis on that exact preprocessed module.
    preprocessed = bitcode.with_suffix(".pre.bc")
    run(wpa, "-ander", "-field-limit=0",
        "-write-ander=" + str(svf_output), preprocessed)
    _, answer = svf_output.read_text().split("------", 1)
    locations = {}
    active = set()
    for line in workload.read_text().splitlines():
        row = line.split()
        if row and row[0] == "location":
            locations[int(row[2])] = int(row[1])
        elif row and row[0] in ("addr", "copy", "load", "store"):
            active.add(int(row[1]))
            if row[0] != "addr":
                active.add(int(row[2]))
    checked = 0
    for line in answer.splitlines():
        if "->" not in line:
            continue
        node, values = line.split("->", 1)
        node = int(node)
        if node not in active:
            continue
        objects = set(map(int, values.strip(" {}\n").split()))
        if not objects.issubset(locations):
            continue  # SVF-created field objects require field collapsing.
        expected = {locations[obj] for obj in objects}
        assert result[node] == expected, (bitcode.name, node, result[node], expected)
        checked += 1
    assert checked > 0, "no SVF nodes compared"
    print(f"{bitcode.stem}: {checked} active nodes agree with SVF Andersen")


def check_example(clang, exporter, reference, hip, source, expected, directory, wpa=None):
    bitcode = directory / f"{source.stem}.bc"
    workload = directory / f"{source.stem}.pta"
    repeat = directory / f"{source.stem}.repeat.pta"
    compile_c(clang, source, bitcode)
    run(exporter, bitcode, workload)
    run(exporter, bitcode, repeat)
    assert workload.read_bytes() == repeat.read_bytes(), "export is not deterministic"
    names, locations, addresses = read_workload(workload)
    result = read_points_to(run(reference, workload).stdout)
    if wpa:
        check_svf(wpa, bitcode, workload, result, directory)
    for variable, targets in expected.items():
        variable_location = locations[addresses[names[variable]]]
        target_objects = {addresses[names[target]] for target in targets}
        actual = result[variable_location]
        assert actual == target_objects, (source.name, variable, actual, target_objects)
    if hip:
        gpu_result = read_points_to(run(hip, workload).stdout)
        assert gpu_result == result, f"HIP mismatch on {source.name}"
    print(f"{source.name}: source-level sets and solver results match")


def check_rejected(clang, exporter, source_text, directory, kind, reason=None):
    source = directory / f"reject_{kind}.c"
    bitcode = directory / f"reject_{kind}.bc"
    workload = directory / f"reject_{kind}.pta"
    source.write_text(source_text)
    compile_c(clang, source, bitcode)
    result = subprocess.run([exporter, bitcode, workload], capture_output=True, text=True)
    assert result.returncode == 1, (kind, result.returncode, result.stderr)
    if reason:
        assert reason in result.stderr, (kind, result.stderr)
    assert not workload.exists(), f"{kind} left a partial workload"
    print(f"{kind}: rejected as unsupported")


def check_audit(clang, exporter, directory):
    source = directory / "audit.c"
    bitcode = directory / "audit.bc"
    report = directory / "audit.tsv"
    source.write_text(
        "extern void unknown_a(void);\n"
        "extern void unknown_b(void);\n"
        "int main(void) { unknown_a(); unknown_b(); return 0; }\n")
    compile_c(clang, source, bitcode)
    run(exporter, "--audit", bitcode, report)
    rows = report.read_text().splitlines()
    assert any("unsupported external or intrinsic call to unknown_a" in row
               for row in rows), rows
    assert any("unsupported external or intrinsic call to unknown_b" in row
               for row in rows), rows
    print("audit: records multiple unsupported sites")


def check_original_graph_conversion(reference, directory):
    root = Path(__file__).resolve().parents[2]
    nodes = directory / "original_nodes.txt.gz"
    constraints = directory / "original_constraints.txt.gz"
    workload = directory / "original_projection.pta"
    report = directory / "original_projection.json"
    with gzip.open(nodes, "wt") as out:
        out.write("9\n5\n0\n")
        out.write("0,0,0\n1,1,0\n2,0,0\n3,2,0\n4,1,0\n5,1,0\n")
        out.write("6,0,0\n7,0,0\n8,0,0\n")
    with gzip.open(constraints, "wt") as out:
        out.write("2,0,1,1,1\n")
        out.write("0,4,6,0,0\n1,5,7,0,0\n")
        out.write("2,6,8,2,1\n3,7,6,3,1\n4,6,8,4,1\n")
    run(sys.executable, root / "tools/svf/convert_original_graph.py",
        nodes, constraints, workload, report)
    metadata = json.loads(report.read_text())
    assert metadata["projected_objects"] == 5, metadata
    result = read_points_to(run(reference, workload).stdout)
    assert result[6] == {3}, result[6]
    assert result[7] == {4}, result[7]
    assert result[8] == {3, 4}, result[8]
    assert result[3] == {4}, result[3]
    print("original graph conversion: field collapse and offset projection match")


def check_heap(clang, exporter, reference, hip, fixtures, directory):
    source = fixtures / "heap.c"
    bitcode = directory / "heap.bc"
    workload = directory / "heap.pta"
    compile_c(clang, source, bitcode)
    run(exporter, bitcode, workload)
    names, locations, addresses = read_workload(workload)
    result = read_points_to(run(reference, workload).stdout)
    sets = {name: result[locations[addresses[names[name]]]]
            for name in ("a", "b", "c", "p")}
    assert all(len(sets[name]) == 1 for name in ("a", "b", "c")), sets
    assert len({frozenset(sets[name]) for name in ("a", "b", "c")}) == 3, sets
    assert sets["p"] == sets["b"], sets
    if hip:
        assert read_points_to(run(hip, workload).stdout) == result
    print("heap.c: allocation sites remain distinct and field load matches")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--clang", required=True)
    parser.add_argument("--exporter", required=True)
    parser.add_argument("--reference", required=True)
    parser.add_argument("--hip")
    parser.add_argument("--svf")
    args = parser.parse_args()
    fixtures = Path(__file__).parent
    with tempfile.TemporaryDirectory() as temp:
        directory = Path(temp)
        check_audit(args.clang, args.exporter, directory)
        check_original_graph_conversion(args.reference, directory)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "copy.c", {"p": {"x"}, "q": {"x"}}, directory,
                      args.svf)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "indirect.c",
                      {"p": {"x", "y"}, "r": {"p"}, "q": {"x", "y"}}, directory,
                      args.svf)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "direct_call.c",
                      {"p": {"x"}, "q": {"x"}}, directory, args.svf)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "fields.c",
                      {"p": {"x", "y"}, "q": {"x", "y"}}, directory)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "array.c",
                      {"p": {"x", "y"}, "q": {"x", "y"}}, directory)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "constant.c", {"p": {"table"}}, directory)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "self_global.c", {"p": {"head"}}, directory)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "memset.c", {"p": {"x"}, "q": {"x"}},
                      directory)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "assert.c", {"p": {"x"}}, directory)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "libc_reads.c", {"p": {"x"}}, directory)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "fprintf.c", {"p": {"x"}, "q": {"x"}},
                      directory)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "exit.c", {"p": {"x"}}, directory)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "pointer_difference.c",
                      {"p": {"x"}, "q": {"x"}}, directory)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "aggregate_copy.c",
                      {"copied": {"first_target", "second_target"}},
                      directory, args.svf)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "aggregate_copy_call.c",
                      {"copied": {"first_target", "second_target"}},
                      directory, args.svf)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "array_entry_copy.c",
                      {"copied": {"target"}}, directory)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "container_offset.c",
                      {"copied": {"target"}}, directory)
        check_heap(args.clang, args.exporter, args.reference, args.hip,
                   fixtures, directory)
        check_rejected(args.clang, args.exporter,
                       (fixtures / "memcpy.c").read_text(), directory,
                       "pointer_memcpy", "unsupported memcpy into")
        check_rejected(args.clang, args.exporter,
                       "struct S { int *p; }; int main(void) { "
                       "struct S a, b; a.p = 0; "
                       "__builtin_memcpy(&b, &a, 1); return 0; }",
                       directory, "partial_pointer_memcpy",
                       "unsupported LLVM memcpy aggregate copy")
        check_rejected(args.clang, args.exporter,
                       "#include <stdlib.h>\n"
                       "struct S { int n; int *p; }; int main(void) { "
                       "struct S *a = malloc(2 * sizeof(*a)); "
                       "struct S *b = malloc(2 * sizeof(*b)); "
                       "__builtin_memcpy(&b[0], &a[1], 8); return 0; }",
                       directory, "partial_array_entry_copy",
                       "unsupported LLVM memcpy aggregate copy")
        check_rejected(args.clang, args.exporter,
                       "struct A { int *p; }; struct B { long n; }; "
                       "static void copy(void *to, void *from) { "
                       "__builtin_memcpy(to, from, 8); } "
                       "int main(void) { struct A a, b; struct B c, d; "
                       "copy(&a, &b); copy(&c, &d); return 0; }",
                       directory, "mixed_copy_calls",
                       "unsupported LLVM memcpy aggregate copy")
        check_rejected(args.clang, args.exporter,
                       "#include <string.h>\n"
                       "struct S { int *p; }; int main(void) { "
                       "struct S s; memset(&s, 0, sizeof(s)); return 0; }",
                       directory, "pointer_memset", "unsupported memset into")
        check_rejected(args.clang, args.exporter,
                       "#include <string.h>\n"
                       "struct S { int *p; }; int main(void) { "
                       "struct S s; memmove(&s, &s, sizeof(s)); return 0; }",
                       directory, "pointer_memmove", "unsupported memmove into")
        for operation in ("memcpy", "memmove", "memset"):
            source = ("#include <string.h>\n"
                      "int main(void) { char bytes[4]; "
                      f"char *p = {operation}(bytes, "
                      + ("0" if operation == "memset" else "bytes")
                      + ", sizeof(bytes)); return p == bytes; }")
            check_rejected(args.clang, args.exporter, source, directory,
                           "used_" + operation,
                           "unsupported used return from " + operation)
        check_rejected(args.clang, args.exporter,
                       "int main(void) { int *p = (int *)7; return p == 0; }",
                       directory, "inttoptr")
        check_rejected(args.clang, args.exporter,
                       "#include <stdint.h>\nint main(void) { int x; "
                       "uintptr_t address = (uintptr_t)&x; "
                       "int *p = (int *)address; return p == &x; }",
                       directory, "pointer_roundtrip",
                       "unsupported pointer arithmetic or cast")
        check_rejected(args.clang, args.exporter,
                       "#include <stddef.h>\n#include <stdint.h>\n"
                       "struct S { int x; int *p; }; "
                       "static struct S *owner(int **p, size_t n) { "
                       "return (struct S *)((uintptr_t)p - n); } "
                       "int main(void) { struct S s; int **v[1] = {&s.p}; "
                       "return owner(v[0], offsetof(struct S, p) + 1) == &s; }",
                       directory, "incorrect_container_offset",
                       "unsupported pointer arithmetic or cast")
        check_rejected(args.clang, args.exporter,
                       "extern int *factory(void); int main(void) { int *p = factory(); return p == 0; }",
                       directory, "external")
        check_rejected(args.clang, args.exporter,
                       "extern int strncmp(int, int, unsigned long); "
                       "int main(void) { return strncmp(1, 2, 3); }",
                       directory, "strncmp_signature",
                       "unsupported signature for strncmp")
        check_rejected(args.clang, args.exporter,
                       "#include <stdio.h>\nint main(void) { int n; printf(\"%n\", &n); return n; }",
                       directory, "printf_write", "unsupported printf %n")
        check_rejected(args.clang, args.exporter,
                       "#include <stdio.h>\nint main(void) { int n; fprintf(stderr, \"%n\", &n); return n; }",
                       directory, "fprintf_write", "unsupported printf %n")
        check_rejected(args.clang, args.exporter,
                       "#include <stdio.h>\nint main(int n, char **v) { return printf(v[n]); }",
                       directory, "printf_dynamic", "unsupported nonliteral printf")
        check_rejected(args.clang, args.exporter,
                       "#include <stdio.h>\nint main(int n, char **v) { return fprintf(stderr, v[n]); }",
                       directory, "fprintf_dynamic", "unsupported nonliteral printf")


if __name__ == "__main__":
    main()
