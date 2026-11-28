# Frozen upstream full-program corpus: exporter eligibility

The candidates in `tools/svf/full_program_corpus.py` were fixed before their
export outcomes were inspected. They are upstream C executables with their
original `main` functions, built from pinned tiny-AES-C and heatshrink
revisions. No source edits, authored clients, or external-call stubs are used.
The script compiles and links LLVM bitcode, attempts export, checks repeated
export and CPU/HIP equality if accepted, and records hashes and graph
statistics. It does **not** benchmark a solver. The committed audit is
[`full-program-eligibility-gfx1200.json`](../benchmarks/results/full-program-eligibility-gfx1200.json).

| Candidate | Result | First exporter rejection | Other unresolved symbols |
| --- | --- | --- | --- |
| tiny-AES-C upstream test | Rejected | `memcpy` | `memcmp`, `printf` |
| heatshrink CLI | Rejected | `memset` | `atoi`, file I/O, `getopt`, `malloc`/`free`, byte/string routines, formatting |
| heatshrink static tests | Rejected | `memset` | test harness and C library routines |
| heatshrink dynamic tests | Rejected | `memset` | test harness, `_setjmp`, and C library routines |

The JSON gives the full unresolved-symbol list for each bitcode module,
including data symbols. It also records source and bitcode SHA-256 hashes,
build flags, source revisions, and the exact exporter error. All four compile
and link as bitcode. None passes the current exporter, which rejects unknown
external calls before producing `pta-v1`. Thus this audit provides **zero
eligible full-program workloads** and no full-program scheduling result.
The three heatshrink candidates share a codebase, so even if accepted they
would not provide three independent applications.

The library-plus-client results remain valid for their stated closed-world
scope. They cannot establish performance on unmodified executables. A
full-program evaluation requires explicit, sound external-call handling and
more independently pinned programs. The first tractable target is the
tiny-AES-C test: it has only three unresolved functions, but any `memcpy`
summary must preserve pointer effects and the report must state the treatment
of C library state. Once exporter eligibility is established, freeze and
measure the accepted set without changing its membership based on timing.

## Reproduce

From the repository root:

```sh
nix develop
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
bash tools/svf/build.sh
python3 tools/svf/full_program_corpus.py
```

The script reuses the exact pinned revisions in `tools/svf/real_corpus.py`.
First use may need network access to fetch them. Bitcode and any accepted
workloads are written under ignored `build/full-program-corpus/`.
