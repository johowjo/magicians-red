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
| tiny-AES-C upstream test | Accepted after narrow external handling | — | `memcpy`, `memcmp`, `printf` modeled as described below |
| heatshrink CLI | Rejected | `memset` | `atoi`, file I/O, `getopt`, `malloc`/`free`, byte/string routines, formatting |
| heatshrink static tests | Rejected | `memset` | test harness and C library routines |
| heatshrink dynamic tests | Rejected | `memset` | test harness, `_setjmp`, and C library routines |

The JSON gives the full unresolved-symbol list for each bitcode module,
including data symbols. It also records source and bitcode SHA-256 hashes,
build flags, source revisions, and the exact exporter error. All four compile
and link as bitcode. The tiny-AES-C test now exports to a 2,363-node,
144-object graph with 1,612 points-to pairs and a maximum set size of six.
Repeated export is byte-identical, and CPU/HIP answers match. This audit
provides **one eligible full-program workload**. It was later timed under the
[frozen final evaluation](final-evaluation.md); the CPU reference is faster
on that program.
The three heatshrink candidates share a codebase, so even if accepted they
would not provide three independent applications.

The tiny-AES-C exporter path permits `memcpy` only when the destination has
an LLVM type with no pointer fields; SVF supplies its existing copy summary.
It accepts `llvm.memcpy` under the same rule. `memcmp` reads bytes and returns
an integer, so it adds no pointer flow. `printf` is accepted only with a
literal format and no `%n` conversion; its arguments are treated as reads,
and C library internal state is outside this program's points-to graph. A
pointer-bearing `memcpy` fixture is explicitly rejected before SVF graph
construction because upstream SVF crashes on that case. This type check is a
conservative guard for the audited AES source, **not** a proof for arbitrary
LLVM opaque-pointer programs that reinterpret storage through C casts.

The library-plus-client results remain valid for their stated closed-world
scope. They cannot establish performance on unmodified executables generally.
More independently pinned programs and broader external-call handling are
needed. The accepted tiny-AES-C workload was timed only after the scheduling
policy was frozen, without changing corpus membership based on timing. A
[guarded byte-operation follow-up](full-program-memops-audit.md) records the
next export blockers for the same pinned candidates.

A later [independent `sc` audit](independent-sc-audit.md) screened 22 further
unmodified upstream test executables and one upstream example. Three cases
export; the map example has 2,034 nodes, and exact-answer benchmarks of it
and the linked-list test also favor the sequential CPU worklist.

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
