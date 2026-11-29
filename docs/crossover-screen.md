# Fixed upstream executable crossover screen

This screen asked whether the existing HIP worklist solver beats the fastest
measured sequential CPU solver on larger, unmodified software inputs. The
21 original C test executables were fixed in `tools/svf/crossover_screen.py`
before this export and timing pass. They span pinned revisions of
[uthash](https://github.com/troydhanson/uthash),
[klib](https://github.com/attractivechaos/klib),
[cJSON](https://github.com/DaveGamble/cJSON), and
[Parson](https://github.com/kgabis/parson). The uthash tests were selected for
source size and data-structure coverage; `test86` is the largest single test
source in that checkout. This is a screening set, not an independent held-out
test: several candidates and the `test86` loss were already known from the
earlier audit. No sources or `main` functions were changed, and no external
call stubs were linked.

The [machine-readable report](../benchmarks/results/crossover-screen-gfx1200.json)
records every candidate, source and bitcode hashes, pinned revisions,
unresolved symbols, first exporter rejection, graph statistics, answer checks,
and all timing rows. Export was repeated byte-for-byte for each accepted
case. CPU reference and HIP solver outputs matched exactly. The reported
seven-repetition medians include every accepted case, without selecting on
performance.

| Project | Original test executables | Accepted | First reported blockers on rejected cases |
| --- | --- | ---: | --- |
| uthash | `test86`, `test92`, `test28`, `test25`, `test43`, `test78`, `test27`, `test63`, `test6`, `test93`, `test87` | 6/11 | Pointer cast constant expression; `exit`; `_setjmp` |
| klib | `krmq_test`, `khash_test`, `kbit_test`, `kstring_test`, `ksort_test`, `kavl_test`, `kbtree_test`, `khash_keith` | 0/8 | `fprintf`, `sprintf`, `srand48`, pointer arithmetic/cast, `atoi` |
| cJSON | `test` | 0/1 | `exit` |
| Parson | `tests` | 0/1 | `puts` |

The exporter stops at the first unsupported operation. A first blocker does
not establish that a single additional model would make the full program
eligible. In particular, the rejected library tests have other unresolved C
library symbols listed in the report. All accepted cases came from uthash.

| Accepted original executable | Nodes | Objects | Points-to pairs | Largest set | Induced copy edges | Fastest sequential CPU solve (ms) | HIP worklist solve (ms) | HIP / CPU |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| uthash `test86` | 4,394 | 88 | 12,424 | 13 | 4,156 | 0.937 | 2.047 | 2.18× |
| uthash `test28` | 1,473 | 15 | 774 | 1 | 469 | 0.097 | 0.897 | 9.28× |
| uthash `test25` | 1,299 | 17 | 663 | 1 | 413 | 0.084 | 0.908 | 10.85× |
| uthash `test78` | 1,228 | 16 | 641 | 1 | 392 | 0.079 | 0.844 | 10.64× |
| uthash `test27` | 1,134 | 13 | 586 | 1 | 355 | 0.073 | 0.878 | 11.94× |
| uthash `test63` | 872 | 54 | 528 | 4 | 226 | 0.081 | 1.245 | 15.34× |

Solve times start from a parsed workload. The sequential comparator is the
faster of the reference and optimized worklist solver for each case. The
four-worker CPU result is also in the report; none of these inputs benefits
from that parallel solver. HIP also loses on parse-plus-solve time: on the
largest graph, its median was 2.601 ms versus 1.535 ms for CPU worklist.
These are one seven-repetition campaign per case, so small timing differences
should not be interpreted as stable. Here all HIP/CPU gaps are large, and
there is no observed parallel speedup on an accepted real executable.

The screen narrows the next experiment. More test source lines did not imply
larger points-to sets: four accepted graphs have maximum set size one. The
largest accepted graph has more propagation but still favors the CPU. Further
case searching alone is unlikely to settle the project goal while export
coverage excludes every program in three of the four repositories. The next
work should broaden supported semantics for independent programs and use the
`test86` phase profile to target a concrete HIP cost. Reserve new programs
before tuning and evaluate every eligible one, including losses.

Reproduce after building the solver and SVF exporter in the Nix development
shell:

```sh
nix develop
python3 tools/svf/crossover_screen.py
```
