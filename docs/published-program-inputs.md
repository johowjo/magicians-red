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

These LLVM exports are **not yet valid `pta-v1` solver inputs**. Our strict exporter stops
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
| Python 2.7.3 | 4,605 | 3,587 | 761 | 10 | 46 |
| Vim 7.3 | 2,197 | 27 | 1,813 | 88 | 55 |

These are static IR sites, not unique source operations or independent
semantic problems. Each initializer or operand reports at most its first
nested constant-cast failure; graph construction could reveal further
problems. Linked-module counts are 4,733 for Python and 2,197 for Vim.
Python's indirect calls dominate, whereas Vim has fewer such sites but many
unsupported C-library calls (`strcpy`, `strcat`, `sprintf`, and others), plus
numeric pointer sentinels. A succession of one-off `strncpy` models will not
make either whole program exportable.

Guarded models for the read-only `strncmp`, `strcasecmp`, and `strncasecmp`
calls removed 415 Vim sites and seven Python sites. The source-level fixture
checks their signatures and retained points-to sets. Vim's 88 reported
constant-cast sites divide into 50 small integer-to-pointer values (40 `-1`,
nine `1`, one `224`) and 38 pointer-to-integer offsets involving dummy
structure globals (`dumdi`, `dumuf`, `dumwc`, `dumsft`, `dumkey`). The first
category represents numeric defaults and sentinels; the second computes
member offsets for container-style pointer arithmetic. These counts are lower
bounds because the audit reports one nested cast per initializer or operand.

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
effort. The remaining gap led us to the original authors' released graphs.

## Original published constraint graphs

The [GPU solver authors' project page](https://cliplab.org/~mario.mendez/)
links to their archived `andersengpu` code. Its `apps/andersen/input/`
directory contains Vim and Python node files, initial constraints,
post-HCD constraints, HCD metadata, and saved solutions. The selective fetcher
downloads these entries from the
[Google Code source archive](https://code.google.com/archive/p/andersengpu)
with ZIP CRC checks. The [file manifest](../benchmarks/results/published-original-graph-manifest.json)
records their hashes. The original graph files remain under ignored `build/`.
Their source revisions are not identified by the graph files, so they should
not be equated with the pinned Vim 7.3 and Python 2.7.3 source builds above.
The archive also has complete file sets for `gcc`, `gdb`, `gimp`, `gs`, `linux`,
`mplayer`, `nh`, `perl`, `php`, `pine`, `svn`, and `tshark`, plus an `ex` example.
Its `gap` entry lacks the original node and constraint files. The fetcher can
select any complete program with `--programs`.

The original graphs include field offsets, which `pta-v1` cannot express.
The conversion script collapses each base object and its field nodes, maps
address seeds to the collapsed object, drops load/store offsets, and turns
GEP constraints into copies. This produces a **field-insensitive projection**
of the authors' real-program constraints. It is a different analysis problem
from the original published field-sensitive graph; the archived saved solution
is not its expected answer. The projected inputs are saved under ignored
`build/published-original-graphs/`, with hashes and counts in the
[Vim projection](../benchmarks/results/published-vim-projection.json) and
[Python projection](../benchmarks/results/published-python-projection.json).

### Exact archived graph validation

The archive also provides post-HCD constraints and HCD tables. The
[`prepare_original_exact.py`](../tools/svf/prepare_original_exact.py) preserves
every GEP offset and expands the archived offline and online HCD rules into a
text input for the [CPU solver](../tools/svf/original_exact.cpp) and
[HIP solver](../tools/svf/original_exact.hip). Both apply address, copy,
offset load/store, GEP, and HCD rules. The HIP solver evaluates indirect
rules from device-resident points-to sets in synchronized epochs. It keeps
two dense bitsets and does not reserve a quadratic dynamic-edge array;
the two bitsets occupy about 10.6 GB for Vim and 508 MB for Python.
The post-HCD saved answer treats object 1 as a sentinel: writes to it and
online HCD merges through it are suppressed. This compatibility convention was
inferred by direct comparison with the archived answers, then checked on `ex`,
Vim, and Python.

| Program | Variables | CPU and HIP saved-answer mismatches | CPU median | HIP median | CPU/HIP |
| --- | ---: | ---: | ---: | ---: | ---: |
| `ex` | 11,078 | 0 / 0 | 4.06 ms | 45.12 ms | 0.09× |
| Vim | 246,944 | 0 / 0 | 5,147 ms | 13,591 ms | 0.38× |
| Python | 92,599 | 0 / 0 | 87,545 ms | 16,732 ms | 5.23× |

Vim produced 46,213,862 points-to facts and Python produced 276,148,304,
exactly their saved answers. Timings are medians of three independent
solve-only invocations on the Radeon RX 9060 XT (`gfx1200`) in the Nix dev
shell. The reported CPU interval starts after graph parsing and includes
points-to allocation and solving; the HIP interval additionally includes
device allocation and upload. Both exclude answer serialization. The raw
[ex](../benchmarks/results/published-exact-ex-gfx1200.json),
[Vim](../benchmarks/results/published-exact-vim-gfx1200.json), and
[Python](../benchmarks/results/published-exact-python-gfx1200.json) timing
records include every run and the generated-graph hashes. The first `ex` HIP
run was 109 ms versus 42–45 ms afterward; this startup variability does not
change its loss.

Python is a real-program exact-graph win against the current sequential CPU
implementation. That CPU solver has not yet been optimized as a strongest
sequential baseline; the archived programs' exact source revisions are
unknown, and these three graphs are no longer held out. This result supports
a concrete parallel speedup on a published software constraint graph, but
does not yet establish the project's final performance claim.
The raw Vim constraints, when solved without HCD, produced 75,458,623 facts
and 28,318 variables with extra facts relative to that answer. Thus the raw
graph is not an interchangeable validation input for the authors' saved result.
The exact HIP solver's full output was compared with the archived answer for
each of `ex`, Vim, and Python: zero mismatched variables in all three.
This is a separate exact-graph path; the original `pta-v1` HIP worklists
still accept only their projected format.
The [ex file hashes](../benchmarks/results/published-ex-graph-manifest.json)
and [Vim/Python file hashes](../benchmarks/results/published-original-graph-manifest.json)
pin the downloaded archive entries.

Run these commands inside the Nix development shell defined in `flake.nix`:

```sh
python3 tools/svf/fetch_original_graphs.py build/published-original-graphs \
  --programs ex vim python
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target pta_original_exact pta_original_exact_hip
python3 tools/svf/prepare_original_exact.py \
  build/published-original-graphs/input/vim_nodes.txt.gz \
  build/published-original-graphs/input/vim_constraints_after_hcd.txt.gz \
  build/published-original-graphs/vim-hcd-exact.txt \
  --hcd build/published-original-graphs/input/vim_hcd.txt.gz
build/pta_original_exact build/published-original-graphs/vim-hcd-exact.txt \
  build/published-original-graphs/vim-hcd-ours.txt
build/pta_original_exact_hip build/published-original-graphs/vim-hcd-exact.txt \
  build/published-original-graphs/vim-hcd-hip.txt
python3 tools/svf/check_original_solution.py \
  build/published-original-graphs/vim-hcd-ours.txt \
  build/published-original-graphs/input/vim_correct_soln_001.txt.gz
python3 tools/svf/check_original_solution.py \
  build/published-original-graphs/vim-hcd-hip.txt \
  build/published-original-graphs/input/vim_correct_soln_001.txt.gz
python3 benchmarks/original_exact_bench.py vim \
  build/published-original-graphs/vim-hcd-exact.txt \
  build/published-exact-vim-repeat.json --repeats 3 --timeout 120
```

### Other archived program graphs

We fetched all 12 remaining complete program graph sets. The
[file manifest](../benchmarks/results/published-other-graph-manifest.json)
pins the downloads, and the [size screen](../benchmarks/results/published-original-graph-screen.json)
records variables, objects, constraint types, and the exact HIP solver's
minimum two-matrix storage. Six programs (`gimp`, `gs`, `linux`, `mplayer`,
`pine`, and `tshark`) require 19.7–232.7 GiB for those matrices alone and
cannot run on the present 16 GB GPU with this representation. `gdb` and
`php` fit by this estimate and have now been checked against their saved
answers. Both CPU and HIP match for gdb. HIP matches for php; its CPU worklist
did not finish within five minutes. Full-output gdb timings and php HIP
resource use are recorded in
[`exact-end-to-end-memory.md`](exact-end-to-end-memory.md). We first validated
four smaller programs that had not guided the exact solver's implementation.

| Graph | Mean facts per variable | CPU median | HIP median | CPU/HIP | Saved-answer mismatches, CPU/HIP |
| --- | ---: | ---: | ---: | ---: | ---: |
| GCC | 68 | 278 ms | 597 ms | 0.47× | 0 / 0 |
| `nh` | 70 | 389 ms | 423 ms | 0.92× | 0 / 0 |
| Perl | 841 | 10,017 ms | 1,050 ms | 9.54× | 0 / 0 |
| SVN | 2,023 | 60,712 ms | 15,892 ms | 3.82× | 0 / 0 |

Every saved-answer check compared all variables. The raw three-run timings
are [GCC](../benchmarks/results/published-exact-gcc-gfx1200.json),
[`nh`](../benchmarks/results/published-exact-nh-gfx1200.json),
[Perl](../benchmarks/results/published-exact-perl-gfx1200.json), and
[SVN](../benchmarks/results/published-exact-svn-gfx1200.json). The separate
[validation records](../benchmarks/results/published-exact-perl-validation.json)
include fact counts and archived-answer comparisons; matching records are
saved for the other three programs. The same solve-only timing method used
for Vim and Python applies here. The high fact densities of Perl and SVN
coincide with HIP wins, while GCC and `nh` are sparse and favor CPU or nearly
tie. This is an observed pattern, not yet a causal explanation; matrix size,
constraint mix, and epoch count also differ. These four cases strengthen the
evidence for a real-program HIP benefit against the current CPU solver, but
the CPU baseline still needs tuning and the selection was not preregistered.

To reproduce one case inside `nix develop`, fetch its five archive files,
prepare its post-HCD graph, check both answers, then time the solve-only path:

```sh
python3 tools/svf/fetch_original_graphs.py build/published-original-graphs \
  --programs perl
python3 tools/svf/prepare_original_exact.py \
  build/published-original-graphs/input/perl_nodes.txt.gz \
  build/published-original-graphs/input/perl_constraints_after_hcd.txt.gz \
  build/published-original-graphs/perl-hcd-exact.txt \
  --hcd build/published-original-graphs/input/perl_hcd.txt.gz
python3 benchmarks/original_exact_validate.py perl \
  build/published-original-graphs build/perl-validation.json --timeout 120
python3 benchmarks/original_exact_bench.py perl \
  build/published-original-graphs/perl-hcd-exact.txt \
  build/perl-timings.json --repeats 3 --timeout 120
```

### Field-insensitive projection

| Graph | Variables | Original constraints | Projected objects | GEP constraints converted to copies |
| --- | ---: | ---: | ---: | ---: |
| Vim | 246,944 | 108,271 | 8,946 | 18,031 |
| Python | 92,599 | 111,531 | 8,618 | 16,100 |

A small conversion fixture passes the CPU reference solver and checks field
collapse, GEP copying, and load/store offsets. Full projected graphs have not
yet completed CPU/HIP differential solving or timing. The next gate is to run
the same projected workload through both solvers, verify identical points-to
sets, then time the fastest sequential CPU worklist against HIP. Report any
memory or time limit before claiming a performance result.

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
python3 tools/svf/fetch_original_graphs.py build/published-original-graphs \
  --manifest benchmarks/results/published-original-graph-manifest.json
python3 tools/svf/convert_original_graph.py \
  build/published-original-graphs/input/vim_nodes.txt.gz \
  build/published-original-graphs/input/vim_constraints.txt.gz \
  build/published-original-graphs/vim-field-insensitive.pta \
  benchmarks/results/published-vim-projection.json
python3 tools/svf/convert_original_graph.py \
  build/published-original-graphs/input/python_nodes.txt.gz \
  build/published-original-graphs/input/python_constraints.txt.gz \
  build/published-original-graphs/python-field-insensitive.pta \
  benchmarks/results/published-python-projection.json
```

The development shell includes ncurses for the Vim build. Python 2.7.3 uses
its checked-in generated AST files; the build marks them as already present
because its generator requires a Python 2 host interpreter. Both scripts
verify the native executables before attempting export.
