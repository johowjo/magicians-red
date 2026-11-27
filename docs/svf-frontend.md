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

The exporter uses SVF's node IDs for variable nodes and gives object nodes
dense IDs in ascending SVF node order. Each object's `location` is its SVF
object node. Address, copy, and load edges keep the corresponding SVF constraint
direction; store edges are written as `store POINTER SOURCE`, reversing the
source/destination order in SVF's store edge. Comments record available SVF
node names, so results can be checked against source variables. Non-pointer
integer address seeds are excluded. The three checked C programs cover ordinary
copies, an indirect store/load, and a direct function call; their expected sets
are asserted independently of the CPU/HIP comparison. Repeated export must
produce identical bytes.

The adapter rejects GEPs, pointer-to-integer and integer-to-pointer casts,
pointer bitcasts, address-space casts, indirect calls, external calls, and
intrinsics other than LLVM lifetime/debug markers. It also rejects any GEP
constraint and a black-hole or constant object seeded into a pointer
node. These cases are outside the `pta-v1` abstraction. The current fixture
suite checks rejection of a GEP and an external call. No whole-program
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
The next frontend step is to audit more SVF/LLVM constructs, support or reject
them explicitly, and extract a pinned set of larger programs before tuning
GPU policies against real workloads.
