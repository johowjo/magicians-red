#!/usr/bin/env python3
"""Check exported constraints against small source-level points-to examples."""

import argparse
from pathlib import Path
import subprocess
import tempfile


def run(*args):
    return subprocess.run(args, check=True, capture_output=True, text=True)


def compile_c(clang, source, output):
    run(clang, "-O0", "-Xclang", "-disable-O0-optnone",
        "-fno-discard-value-names", "-emit-llvm", "-c", source, "-o", output)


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


def check_example(clang, exporter, reference, hip, source, expected, directory):
    bitcode = directory / f"{source.stem}.bc"
    workload = directory / f"{source.stem}.pta"
    repeat = directory / f"{source.stem}.repeat.pta"
    compile_c(clang, source, bitcode)
    run(exporter, bitcode, workload)
    run(exporter, bitcode, repeat)
    assert workload.read_bytes() == repeat.read_bytes(), "export is not deterministic"
    names, locations, addresses = read_workload(workload)
    result = read_points_to(run(reference, workload).stdout)
    for variable, targets in expected.items():
        variable_location = locations[addresses[names[variable]]]
        target_objects = {addresses[names[target]] for target in targets}
        actual = result[variable_location]
        assert actual == target_objects, (source.name, variable, actual, target_objects)
    if hip:
        gpu_result = read_points_to(run(hip, workload).stdout)
        assert gpu_result == result, f"HIP mismatch on {source.name}"
    print(f"{source.name}: source-level sets and solver results match")


def check_rejected(clang, exporter, source_text, directory, kind):
    source = directory / f"reject_{kind}.c"
    bitcode = directory / f"reject_{kind}.bc"
    workload = directory / f"reject_{kind}.pta"
    source.write_text(source_text)
    compile_c(clang, source, bitcode)
    result = subprocess.run([exporter, bitcode, workload], capture_output=True, text=True)
    assert result.returncode != 0, f"{kind} unexpectedly exported"
    assert not workload.exists(), f"{kind} left a partial workload"
    print(f"{kind}: rejected as unsupported")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--clang", required=True)
    parser.add_argument("--exporter", required=True)
    parser.add_argument("--reference", required=True)
    parser.add_argument("--hip")
    args = parser.parse_args()
    fixtures = Path(__file__).parent
    with tempfile.TemporaryDirectory() as temp:
        directory = Path(temp)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "copy.c", {"p": {"x"}, "q": {"x"}}, directory)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "indirect.c",
                      {"p": {"x", "y"}, "r": {"p"}, "q": {"x", "y"}}, directory)
        check_example(args.clang, args.exporter, args.reference, args.hip,
                      fixtures / "direct_call.c",
                      {"p": {"x"}, "q": {"x"}}, directory)
        check_rejected(args.clang, args.exporter,
                       "int main(void) { int a[2]; int *p = &a[1]; return *p; }",
                       directory, "gep")
        check_rejected(args.clang, args.exporter,
                       "extern int *factory(void); int main(void) { int *p = factory(); return p == 0; }",
                       directory, "external")


if __name__ == "__main__":
    main()
