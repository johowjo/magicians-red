# Inputs from the published GPU points-to studies

The [2012 GPU Andersen study](https://iss.oden.utexas.edu/Publications/Papers/medez-lojo12.pdf)
uses 14 C programs, including Vim and Python. The
[2013 heterogeneous CPU–GPU study](https://www.cse.unsw.edu.au/~jingling/papers/hipc13.pdf)
also uses both. Their papers identify program names and initial graph sizes,
but do not pin source revisions or publish the precise source-to-constraint
conversion used for each table entry. This audit therefore uses pinned
releases near the papers' period. It is a same-program-family experiment, not
a reproduction of their exact graphs or timings.

| Program | Pinned upstream source | Native executable | Linked C translation units | Whole-program LLVM bitcode | Export from linked bitcode | Export after `internalize,globaldce` retaining `main` |
| --- | --- | --- | ---: | ---: | --- | --- |
| Vim | [`v7.3`](https://github.com/vim/vim/tree/v7.3), `7f03644116399ebcf036ef7ea9f62391a948ff54` | `vim --version` passes | 49 | 5,202,828 bytes | Rejected: `inttoptr (i64 224 to ptr)` in a constant initializer | Same rejection |
| Python | [`v2.7.3`](https://github.com/python/cpython/tree/v2.7.3), `e95a8f6ff1830bcd59e149b52174a82276fed0f3` | `python -V` passes | 113 | 9,662,376 bytes | Rejected: `strncpy` | Same rejection |

The scripts compile the unmodified upstream code into native executables,
capture the actual C compile commands, recompile those translation units to
LLVM bitcode, and link the bitcode corresponding to the native executable.
They try the full module and a version trimmed to code reachable from the
original `main`. Each [Vim audit](../benchmarks/results/published-vim-eligibility.json)
and [Python audit](../benchmarks/results/published-python-eligibility.json)
records the source revision, flags, native smoke result, bitcode hashes,
unresolved symbols, and both exporter outcomes. Generated source checkouts,
build artifacts, and bitcode stay under ignored `build/` paths.

These are **not yet valid `pta-v1` solver inputs**. Our strict exporter stops
at its first unsupported construct, so the reported blockers are lower bounds
on the required frontend work. The linked Vim and Python bitcode modules have
160 and 217 unresolved symbols respectively, including ordinary C library and
operating-system calls. No CPU or HIP solver timing is claimed for either
program.

The first follow-up added guarded handling for literal-format `fprintf`
without `%n`, termination calls, and scalar pointer differences produced by
subtracting two `ptrtoint` values. Source-level fixtures check retained
points-to sets and reject writing or nonliteral `fprintf` formats. Python's
first blocker advanced from `fprintf` through `exit` and a scalar pointer
difference in `parsetok` to `strncpy`. That call writes into a buffer returned
by `PyObject_Malloc`, whose storage type the current exporter cannot prove
pointer-free. Vim's first blocker is now identified precisely as the numeric
integer 224 cast to a pointer in Vim's `option.c` default-value table. The source
stores numeric option defaults in a `char_u *` field, so this value is data,
not an object address. Supporting it requires an audited model for these
tagged defaults; treating 224 as an ordinary object would make the exported
answer misleading. The saved JSON files contain the current outcomes.

## Whole-module blocker inventory

The exporter also has a diagnostic `--audit INPUT.bc OUTPUT.tsv` mode. It uses
the same strict checks as export, records rejected IR sites, and stops before
building the SVF graph. The pinned-program scripts save summaries in
[`published-python-blockers.json`](../benchmarks/results/published-python-blockers.json)
and [`published-vim-blockers.json`](../benchmarks/results/published-vim-blockers.json),
with separate `-linked` summaries for the unpruned bitcode. Raw TSV files
remain in the ignored `build/` directories. Counts below are for bitcode
after `internalize,globaldce` retaining `main`.

| Program | Unsupported sites | Indirect calls | External or intrinsic calls | Constant pointer casts | Unproven byte destinations |
| --- | ---: | ---: | ---: | ---: | ---: |
| Python 2.7.3 | 4,612 | 3,587 | 768 | 10 | 46 |
| Vim 7.3 | 2,612 | 27 | 2,228 | 88 | 55 |

These are static IR sites, not unique source operations or independent
semantic problems. Each initializer or operand reports at most its first
nested constant-cast failure; graph construction could reveal further
problems. Linked-module counts are 4,741 for Python and 2,612 for Vim.
Python's indirect calls dominate, whereas Vim has fewer such sites but many
unsupported C-library calls (`strncmp`, `strcpy`, `strcat`, and others), plus
numeric pointer sentinels. A succession of one-off `strncpy` models will not
make either whole program exportable.

The first Python `strncpy` is in `Parser/parsetok.c`: it copies tokenizer
bytes into `str`, allocated by `PyObject_MALLOC(len + 1)`, and then appends a
zero byte. The LLVM call to `PyObject_Malloc` is internal, and the destination
reaches `strncpy` through a local pointer slot. The current byte-destination
check cannot establish that this allocation's bytes are free of pointer
values, so it correctly rejects the call. A safe model would need to prove
fresh allocation and pointer-free use of this destination at every accepted
call site; the other 37 `strncpy` sites require separate checks. The larger
frontend work is sound indirect-call resolution and audited library summaries.
On this evidence Vim is the nearer whole-program target: it has fewer rejected
sites and far fewer indirect calls. This is a work-priority choice, not a
claim that Vim will export soon or that site count measures implementation
effort. Its next useful work is to classify numeric pointer constants and
build reusable summaries for the most common library call families.

The scale and semantic mismatch matter. The published 2013 paper reports
92,599 variables for Python and 246,944 for Vim in its own initial graphs;
these are not node counts from our frontend. Our current largest accepted
unmodified executable has 4,394 nodes. A meaningful same-program comparison
requires a documented model for pointer casts, indirect calls, and external
library effects, followed by exact-answer checks and benchmarks on the
resulting graphs. A future input should preserve the whole executable and
record any exclusions explicitly. These two pinned programs give a concrete
frontend target without silently dropping constraints.

Reproduce from the repository root after building the solver and SVF exporter:

```sh
nix develop
python3 tools/svf/published_vim.py
python3 tools/svf/published_python.py
```

The development shell includes ncurses for the Vim build. Python 2.7.3 uses
its checked-in generated AST files; the build marks them as already present
because its generator requires a Python 2 host interpreter. Both scripts
verify the native executables before attempting export.
