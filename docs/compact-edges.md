# Compact edges in the HIP worklist

The HIP worklist now stores input copy edges as sorted CSR slices. Load and
store discoveries use a per-source open-addressed hash table to deduplicate
new edges, including simultaneous discoveries of the same edge. A new edge is
appended to that source's dynamic adjacency slice and immediately propagates
the source's existing points-to set. Later epochs propagate deltas over both
static and dynamic slices.

Each dynamic slice is bounded by the number of possible load/store discoveries
for that source, capped at the number of variable nodes. The hash table has at
least twice that many slots. This removes the unconditional quadratic edge
allocation. The bound can still be quadratic when the constraints themselves
can create a dense graph. The points-to sets and epoch buffers remain dense.

For 2,048 variables, the previous outgoing array used 32 MiB and its
deduplication matrix used 16 MiB, totaling 48 MiB before points-to sets. The
new edge arrays reserve about 80 KiB for the `wide_fanout` case and about
288 KiB for `indirect_growth`, excluding general solver buffers. These are
layout calculations, not peak-VRAM measurements.

## Measurements

The table reports median solve-from-parsed milliseconds on the Radeon RX 9060
XT (`gfx1200`). It includes allocation, transfers, solver epochs, and answer
materialization. The 1,024-node cases used five repetitions; 2,048-node cases
used three. CPU and dense HIP outputs matched in the stress-corpus runs; the
benchmark also checks the HIP worklist's fixed point. The HIP differential
suite checks its exact answer against the reference, including a focused
concurrent duplicate-edge case.

| Nodes | Profile | Old HIP worklist | Compact HIP worklist | CPU worklist |
| ---: | --- | ---: | ---: | ---: |
| 1,024 | Singletons | 1.436 | 0.319 | 0.079 |
| 1,024 | Mixed | 1.633 | 0.477 | 0.170 |
| 1,024 | Clustered | 1.734 | 0.628 | 0.273 |
| 1,024 | Scattered | 1.721 | 0.603 | 0.279 |
| 1,024 | Wide fan-out | 6.615 | 5.295 | 3.763 |
| 1,024 | Indirect growth | 2.226 | 1.111 | 0.566 |
| 2,048 | Singletons | 21.989 | 0.407 | 0.175 |
| 2,048 | Mixed | 19.247 | 0.691 | 0.359 |
| 2,048 | Clustered | 19.547 | 0.933 | 0.580 |
| 2,048 | Scattered | 20.468 | 0.925 | 0.546 |
| 2,048 | Wide fan-out | 31.447 | 11.334 | 9.966 |
| 2,048 | Indirect growth | 21.520 | 3.432 | 2.144 |

The CPU worklist remains faster on every case. The improvement is largest on
sparse graphs because the old solver allocated, transferred, and scanned the
quadratic edge arrays even when few edges existed. Wide fan-out still pays for
many point-set updates and answer materialization.

The old measurements are in
[`stress-1024-gfx1200.json`](../benchmarks/results/stress-1024-gfx1200.json)
and [`stress-2048-gfx1200.json`](../benchmarks/results/stress-2048-gfx1200.json).
The new measurements are in
[`stress-1024-compact-edges-gfx1200.json`](../benchmarks/results/stress-1024-compact-edges-gfx1200.json)
and [`stress-2048-compact-edges-gfx1200.json`](../benchmarks/results/stress-2048-compact-edges-gfx1200.json).
Reproduce the reports with the commands in [stress-corpus.md](stress-corpus.md).
