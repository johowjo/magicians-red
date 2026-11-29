# First LLVM/SVF extraction milestone

The later pinned library-plus-client evaluation, including all HIP
representation variants, is documented in [heldout-corpus.md](heldout-corpus.md).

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

The adapter generally rejects pointer-to-integer and integer-to-pointer casts,
pointer bitcasts, address-space casts, indirect calls, unknown external calls,
and intrinsics other than recognized LLVM memory copies and lifetime/debug
markers. It accepts direct `malloc` and `free` calls with SVF's allocation
model. It also accepts `memcpy` into visibly pointer-free storage, `memcmp`,
and literal-format `printf` without `%n`; see the
[full-program corpus audit](full-program-corpus.md) for their scope and limits.
It now accepts literal-format `fprintf` without `%n`, guarded `exit`/`_Exit`
calls, and scalar pointer subtraction formed from two single-use `ptrtoint`
instructions. It still rejects recovered integer pointers and unknown
byte writes. The [published-program audit](published-program-inputs.md)
documents where the whole Vim and Python executables stop.
Guarded read-only `strncmp`, `strcasecmp`, and `strncasecmp` summaries have
also been added. Their pointer arguments are read without propagating or
writing points-to values; calls with incompatible signatures are rejected.
For broad eligibility checks, `pta_svf_export --audit INPUT.bc OUTPUT.tsv`
records rejected IR sites before graph construction. This diagnostic mode
does not produce a solver input. The pinned-program scripts summarize its
results in the [published-program audit](published-program-inputs.md).
It rejects a black-hole object seeded
into a pointer node. SVF's canonical constant object is accepted; distinct
read-only globals can merge under that upstream abstraction. These cases are
outside the `pta-v1` abstraction. The fixture suite checks constant and
self-referential globals,
distinct `malloc` sites, a pointer cast rejection, and an external call
rejection. No whole-program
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
break-even threshold.

## Larger open-source units

After the same build, run `python3 tools/svf/real_corpus.py --repetitions 9`
inside `nix develop`. It pins [tiny-AES-C](https://github.com/kokke/tiny-AES-c)
at `23856752fbd139da0b8ca6e471a13d5bcc99a08d`,
[heatshrink](https://github.com/atomicobject/heatshrink) at
`7d419e1fa4830d0b919b9b6a91fe2fb786cf3280`, and SVF's Test-Suite at
`2197e8f5a6c7357eb8ed9aa83d097ac5ead96bfa`. The AES unit uses ECB mode;
heatshrink includes its encoder and decoder with static allocation and the
byte-buffer routines in `tools/svf/byte_libc.c`. The linked-list case supplies
pointer-heavy contrast. All are compiled at `-O0` with value names preserved;
the script writes bitcode, workloads, and `build/real-corpus/report.json`.
This is library code plus one real-program-derived test, not linked complete
applications. No client call graph is included for the two libraries.

On the `gfx1200` host, nine-repetition median solve-from-parsed times were:

| Unit | Nodes | Objects | Max set | PT density | Dense set bytes | Final CSR bytes | CPU ref ms | HIP dense ms | HIP epochs |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| AES ECB | 1,620 | 62 | 1 | 0.096% | 12,960 | 6,868 | 0.022 | 2.16 | 2 |
| Heatshrink | 2,433 | 221 | 1 | 0.058% | 77,856 | 10,980 | 0.051 | 9.56 | 12 |
| Linked list | 152 | 22 | 2 | 3.59% | 1,216 | 1,092 | 0.013 | 0.76 | 17 |

The byte estimates cover one points-to matrix only. Dense uses one 64-bit
bitset per node; final CSR uses 32-bit offsets and object IDs. CSR is an
immutable answer format, so its size is a lower bound for a mutable sparse GPU
solver, not a measured GPU allocation. CPU and HIP produced identical sets for
each workload. SVF merges read-only constants in these measurements, which
reduces object identity precision. The large units' tiny sets suggest a sparse
representation, but
the measurements do not yet compare a sparse GPU implementation or show a GPU
speedup. A broader corpus needs programs with higher pointer fan-out and a
modeled client call graph before setting adaptive thresholds.
