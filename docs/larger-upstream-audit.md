# Larger unmodified upstream executable screen

Six original C test executables were selected before exporter outcomes from
three independently pinned projects: [uthash](https://github.com/troydhanson/uthash),
[cJSON](https://github.com/DaveGamble/cJSON), and
[Parson](https://github.com/kgabis/parson). The uthash tests were chosen for
source size and data-structure coverage, including `test86.c`, the largest
single uthash test source in the pinned checkout. The complete audit with
revision and input hashes, unresolved symbols, repeat-export checks, and
exact CPU/HIP answer checks is
[`larger-upstream-eligibility-gfx1200.json`](../benchmarks/results/larger-upstream-eligibility-gfx1200.json).
`tools/svf/larger_corpus.py` reproduces it in the Nix dev shell. Sources are
unmodified; no authored client or external-call stub is linked.

| Original executable | Export | First blocker or graph size |
| --- | --- | --- |
| uthash `test86` | Accepted | 4,394 nodes, 88 objects |
| uthash `test25` | Accepted | 1,299 nodes, 17 objects |
| uthash `test92` | Rejected | Pointer cast constant expression |
| uthash `test43` | Rejected | External `exit` call |
| cJSON `test` | Rejected | External `exit` call |
| Parson `tests` | Rejected | External `puts` call |

The first rejection does not describe every missing model. The cJSON and
Parson executables reference many other C library functions, including
allocation, byte/string handling, formatting, and file I/O; the audit lists
each unresolved symbol. Adding `exit` or `puts` alone would not make either
program eligible. The original uthash `test86` also runs natively with its
assertions passing.

The accepted uthash `test86` graph is the largest currently exported
unmodified executable: 4,394 nodes, 12,424 points-to pairs, maximum set size
13, and 4,156 induced copy edges. A seven-repetition exact-answer benchmark
using `build/pta_hip_bench build/full-program-corpus/uthash-test86.pta 7 4`
measured solve-from-parsed medians of **1.155 ms** for sequential CPU
worklist, **1.836 ms** for HIP worklist, 1.992 ms for HIP chunk-indexed
worklist, and 1.951–2.029 ms for one to four CPU parallel workers. The CPU
reference solver took 2.317 ms. Parse-plus-solve medians were 1.889 ms for
CPU worklist and 2.390 ms for HIP worklist. HIP is closer than on the smaller
accepted executables, but still loses to the strongest sequential CPU solver.
These are exploratory timings on a screened training candidate, not a frozen
held-out evaluation.

One diagnostic HIP worklist profile reported 16 epochs. Upload took 0.497 ms;
prepare, discovery, propagation, delta, and active readback took 0.454,
0.462, 0.362, 0.344, and 0.327 ms respectively. The diagnostic tool
synchronizes between phases, so those numbers must not be summed as the
benchmark latency. This input has substantially more pointer propagation
than the earlier `sc` map example and is a better basis for one focused HIP
algorithm experiment. A fresh, independent input must be reserved before
tuning to test whether any improvement generalizes.

Reproduce after building the solver and SVF exporter inside `nix develop`:

```sh
python3 tools/svf/larger_corpus.py
build/pta_hip_bench build/full-program-corpus/uthash-test86.pta 7 4
build/pta_hip_worklist_profile build/full-program-corpus/uthash-test86.pta
```
