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
| Vim | [`v7.3`](https://github.com/vim/vim/tree/v7.3), `7f03644116399ebcf036ef7ea9f62391a948ff54` | `vim --version` passes | 49 | 5,202,828 bytes | Rejected: pointer-cast constant expression | Same rejection |
| Python | [`v2.7.3`](https://github.com/python/cpython/tree/v2.7.3), `e95a8f6ff1830bcd59e149b52174a82276fed0f3` | `python -V` passes | 113 | 9,662,376 bytes | Rejected: `fprintf` | Same rejection |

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
operating-system calls. Modeling `fprintf` alone would not make Python sound.
No CPU or HIP solver timing is claimed for either program.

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
