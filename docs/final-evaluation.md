# Frozen full-program evaluation

The [protocol](final-evaluation-protocol.md) and benchmark harness were
committed as `7a7b75e` before any timing. The evaluated upstream tiny-AES-C
test workload matched the frozen SHA-256
`f5a1a291a2fe82f683c5de76c71adbed2619cbe82261b185acf3690bad98672e`.
The Radeon RX 9060 XT (`gfx1200`) ran three campaigns with nine trials per
variant inside the pinned Nix dev shell. Every HIP solve, including the
instrumented and parse-plus-solve invocations, matched the CPU worklist's
complete points-to sets and induced edges. The CPU benchmark checked each
variant's fixed point. Raw campaign rows, order, and ranges are in
[`final-evaluation-gfx1200.json`](../benchmarks/results/final-evaluation-gfx1200.json).

## Latency

All values are the median of the three campaign medians, in milliseconds.
`Parse + solve` excludes compilation and SVF export. The primary metric is
solve from an already parsed workload.

| Solver | Solve | Parse + solve |
| --- | ---: | ---: |
| CPU reference | 0.136 | 0.410 |
| CPU worklist | 0.209 | 0.485 |
| CPU parallel, 1 thread | 0.520 | 0.757 |
| CPU parallel, 2 threads | 0.641 | 0.867 |
| CPU parallel, 4 threads | 0.623 | 0.877 |
| CPU parallel, 8 threads | 0.738 | 0.985 |
| HIP dense worklist | 1.145 | 1.419 |
| HIP compact, full scan | 1.688 | 1.952 |
| HIP cardinality adaptive, full scan | 1.967 | 2.215 |
| HIP occupancy adaptive, full scan | 1.957 | 2.212 |
| HIP compact, active source | 1.675 | 1.942 |
| HIP cardinality adaptive, active source | 1.932 | 2.187 |
| HIP occupancy adaptive, active source | 1.939 | 2.205 |
| HIP compact, bucketed | 2.066 | 2.333 |
| HIP cardinality adaptive, bucketed | 2.334 | 2.579 |
| HIP occupancy adaptive, bucketed | 2.333 | 2.585 |

The CPU reference is fastest on this graph. The fastest HIP variant, dense
worklist, takes 8.4 times its solve latency and 5.5 times the CPU worklist's.
Its campaign medians span 1.142–1.189 ms, versus 0.136–0.147 ms for the CPU
reference. The result is stable across the three campaigns, though they are
all from one machine and session.

## Representation and scheduling

The graph has 2,363 nodes and 144 objects, but its largest points-to set has
only six objects. No adaptive conversion occurred in any variant. Therefore
the adaptive policy is not meaningfully exercised by this program; its extra
metadata and checks only add cost. The instrumented logical points-to storage
was 226,848 bytes for dense, 155,432 bytes for compact, and 212,144 bytes for
either adaptive policy. Compact saves about 31% of this narrow storage measure
relative to dense, yet solves about 47% slower here.

Active-source discovery reduces its instrumented discovery phase, but total
solve latency changes little: compact full scan is 1.688 ms and compact active
is 1.675 ms. Bucketing raises compact active solve latency to 2.066 ms; its
instrumented scheduling phase alone is around 0.39 ms. The memory readings
from `hipMemGetInfo` are sampled device-wide deltas and vary between campaigns
(for example dense: 157–224 MiB). They are retained in the raw results, but
do not support a precise total-memory ranking of these variants.

## Scope and remaining work

This is an independent, unmodified **single full program**. Three other
predeclared executables were rejected by the exporter at unsupported external
calls, as recorded in the [full-program corpus](full-program-corpus.md). The
earlier library clients informed GPU design, so their timing is not an
independent final scheduling test. This evaluation supports a narrow negative
result for tiny-AES, not a general claim about GPU performance or the
adaptive policy on real programs with large points-to sets. A broader eligible
full-program corpus, semantic cross-checks against SVF, and independent
large-set programs remain necessary for those claims.

A later [exact archived-graph experiment](published-program-inputs.md#exact-archived-graph-validation)
found Python, Perl, and SVN graphs where a separate exact HIP solver beats
the current sequential CPU implementation. That experiment uses different
graph semantics and solvers; its result does not change this frozen tiny-AES
measurement.

Reproduce this table by building in `nix develop`, generating the frozen
`build/full-program-corpus/tiny-aes-upstream-test.pta` as documented in the
[corpus audit](full-program-corpus.md), and running
`python3 benchmarks/final_evaluation.py` from the repository root. The runner
checks the workload hash and saves all campaign rows; the JSON summary gives
the table's unrounded medians and ranges.
