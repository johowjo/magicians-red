# Independent upstream `sc` executable audit

The pinned [tezc/sc](https://github.com/tezc/sc) revision
`0dc5fdf84983efa14d79e759249f74b89363ccb5` supplies 22 unmodified
upstream test executables and an original map example with its own `main`.
`tools/svf/sc_corpus.py` compiles each entry with its matching library
sources, without authored clients or external-call stubs. The full source
hashes, bitcode hashes, unresolved
symbols, exporter decisions, and accepted graph statistics are in
[`sc-export-audit-gfx1200.json`](../benchmarks/results/sc-export-audit-gfx1200.json).

Three entries export with repeatable bytes and exact CPU/HIP answers:

| Test | Nodes | Objects | Points-to pairs | Maximum set |
| --- | ---: | ---: | ---: | ---: |
| disjoint-set | 385 | 27 | 350 | 3 |
| linked-list | 949 | 62 | 1,513 | 6 |
| map example | 2,034 | 145 | 980 | 2 |

The other 20 tests do not export: 19 reach a guarded frontend rejection,
and the `sc` umbrella test has duplicate `test1` definitions when its two
source files are linked. The complete map test is the largest candidate by
source size, but its original test code uses integer constants as fake
pointers, which the exact-answer exporter rejects. SVF's own Andersen run on
that bitcode reports 9,184 constraint graph nodes and maximum points-to set
size 6; that number is **not** an exported workload or a solver benchmark.
Other first blockers include `snprintf`, `strcpy`, pointer arithmetic,
`memcpy` into unproven storage, `clock_gettime`, and
thread and file APIs. The audit records the first rejection and the complete
unresolved-symbol list for each case. Passing the first guard alone would not
make a rejected program eligible.

The exporter now admits narrowly checked `srand`, `rand`, `strcmp`, and
`strlen` calls. These pass only scalar values or read pointer arguments and
do not add pointer assignments in the analyzed program. This change exposes
the next genuine blocker in the map and other tests; it does not make them
eligible. C library hidden state is outside this closed-world graph.

The original map example exports after LLVM `internalize,globaldce` with
`main` retained. This removes unreachable map variants while preserving the
complete executable entry path. The exporter accepts `calloc` as an allocation
site through SVF's model and permits `llvm.memcpy` between matching array
entry types only when the copied length is the full entry size. A fixture
checks the resulting pointer flow and a partial pointer-bearing entry copy
remains rejected. The map example is larger than the previously accepted
`c-list` executable by node count, but its maximum points-to set has only two
objects and it is smaller than the accepted tiny-AES-C test.

An exploratory seven-repetition run on the accepted linked-list executable,
using `build/pta_hip_bench build/full-program-corpus/sc-linked-list.pta 7 4`,
checked each CPU/HIP result against the reference before timing. Solve-from-
parsed medians were 0.158 ms for sequential CPU worklist, 0.293 ms for one
CPU parallel worker, 0.423 ms for two, 0.506 ms for four, 1.181 ms for HIP
worklist, and 1.324 ms for HIP chunk-indexed worklist. HIP dense took 1.963
ms. This independent real executable supplies another exact-answer loss for
HIP; it does not establish the requested parallel speedup.

An exploratory seven-repetition map-example run using
`build/pta_hip_bench build/full-program-corpus/sc-map-example.pta 7 4`
measured solve-from-parsed medians of 0.231 ms for sequential CPU worklist,
0.658 ms for one CPU parallel worker, 0.749 ms for two, 0.778 ms for four,
1.574 ms for HIP worklist, and 1.770 ms for HIP chunk-indexed worklist.
The reference CPU solver measured 0.185 ms and HIP dense 11.131 ms. All
variants passed exact-answer checks before timing. This is an additional
real-input HIP loss, not a held-out final result.

Reproduce inside the repository Nix dev shell after building the solver and
SVF exporter:

```sh
python3 tools/svf/sc_corpus.py
build/pta_hip_bench build/full-program-corpus/sc-linked-list.pta 7 4
build/pta_hip_bench build/full-program-corpus/sc-map-example.pta 7 4
```

The script checks out the pinned upstream revision into ignored
`build/real-sc` and writes intermediate workloads under ignored
`build/full-program-corpus`.
