# First LLVM/SVF extraction milestone

The optional adapter in `tools/svf` exports a **pre-analysis** SVF constraint
graph into `pta-v1`. It does not export SVF's computed points-to answers.
The tested upstream revision is
`1a55605f1a4f1fffd0ea98c8999a93e304970f10` (SVF 3.4) with LLVM 21.1.8.
`flake.nix` pins the Nix toolchain and includes LLVM development files, Z3,
Clang, Python, CMake, and HIP on the Linux host.

From the repository root:

```sh
nix develop
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
bash tools/svf/build.sh
```

The last command fetches the exact SVF revision into ignored `build/`, builds
and installs it there, builds `build/svf-export/pta_svf_export`, and runs the
source-level fixture test. It requires network access on first use. To export
another small C program:

```sh
clang -O0 -Xclang -disable-O0-optnone -fno-discard-value-names \
  -emit-llvm -c example.c -o build/example.bc
build/svf-export/pta_svf_export build/example.bc build/example.pta
build/pta_ref build/example.pta
build/pta_hip_solver build/example.pta
build/pta_hip_bench build/example.pta 9 8
```

The exporter uses SVF's node IDs for variable nodes and gives base object nodes
dense IDs in ascending SVF node order. Each object's `location` is its SVF
base object node. GEP value edges become copies, and any GEP object is merged
with its base allocation. This is a field-insensitive abstraction: reads of
different fields or array elements may both see every object stored in the
aggregate. Address, copy, and load edges keep the corresponding SVF constraint
direction; store edges are written as `store POINTER SOURCE`, reversing the
source/destination order in SVF's store edge. Comments record available SVF
node names, so results can be checked against source variables. Non-pointer
integer address seeds are excluded. The three checked C programs cover ordinary
copies, an indirect store/load, and a direct function call; their expected sets
are asserted independently of the CPU/HIP comparison. Struct-field and array
examples assert the expected field-insensitive overapproximation. For the
three examples without GEP, the test also compares active exported nodes with
SVF's `wpa -ander` output after mapping object IDs. Repeated export must
produce identical bytes.

The adapter rejects pointer-to-integer and integer-to-pointer casts,
pointer bitcasts, address-space casts, indirect calls, external calls, and
intrinsics other than LLVM lifetime/debug markers. It also rejects a black-hole
or constant object seeded into a pointer node. These cases are outside the
`pta-v1` abstraction. The current fixture suite checks rejection of a pointer
cast and an external call. No whole-program
soundness claim applies to other C or C++ programs yet; unsupported LLVM and
SVF constructs need a broader audit before a representative corpus can be
exported safely.

## First measured examples

The checked examples contain 27/37 SVF variable nodes and 7/9 object nodes,
respectively. On the Linux `gfx1200` host, with nine benchmark repetitions,
median solve-from-parsed times were:

| C example | CPU worklist | HIP dense | HIP worklist |
| --- | ---: | ---: | ---: |
| `copy.c` | 0.0024 ms | 0.3341 ms | 0.5094 ms |
| `indirect.c` | 0.0040 ms | 0.3948 ms | 0.6083 ms |

These are correctness and overhead examples, not a representative performance
corpus. GPU allocation, upload, and kernel launch costs dominate at this size.
## Pinned external examples

`python3 tools/svf/corpus.py` extracts four tests from [SVF's Test-Suite](https://github.com/SVF-tools/Test-Suite)
at commit `2197e8f5a6c7357eb8ed9aa83d097ac5ead96bfa`. Run it inside
`nix develop` after building the project and exporter. It checks CPU/HIP output
equality, then writes bitcode, workloads, and `build/svf-corpus/report.json`.
The selected `complex_tests` are small, real-program-derived swap examples,
not full production applications. They avoid unsupported external calls. The
following host measurements used five repetitions on the `gfx1200` machine;
times are median solve-from-parsed milliseconds.

| Test | Nodes | Objects | Induced copy edges | Points-to density | CPU reference | HIP dense | HIP epochs |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `swap-array` | 61 | 12 | 18 | 6.0% | 0.0054 | 0.4466 | 8 |
| `swap-struct` | 60 | 12 | 18 | 6.1% | 0.0052 | 0.4299 | 8 |
| `cond-swap` | 67 | 14 | 18 | 4.5% | 0.0047 | 0.5279 | 10 |
| `swap-recursion` | 86 | 17 | 24 | 3.6% | 0.0053 | 0.4998 | 10 |

The point sets contain at most two objects each. These examples support storing
points-to sets sparsely, but are far too small to establish GPU speedups or a
break-even threshold. The next measurement should include larger programs with
compatible call and allocation semantics, then compare memory use and runtime
of sparse versus dense GPU storage at those scales.
