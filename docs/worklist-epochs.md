# HIP worklist epoch profile and device queue

The HIP worklist previously copied the full points-to matrix at every epoch,
uploaded the active-node array, and downloaded one active flag per node. It
now accumulates contributions in a zeroed device buffer. The delta kernel
merges those contributions into the current points-to matrix and clears the
buffer for the next epoch. The same kernel deduplicates active nodes and
appends them to a device queue. The host reads one queue length to decide
whether another epoch is needed. Load/store edge discovery still receives the
old current set and delta for the epoch, so newly discovered edges propagate
all pre-existing source facts before the merge.

`pta_hip_worklist_profile FILE` reports a warmed-up phase breakdown. Timing
mode synchronizes after each device phase, so it is diagnostic rather than a
substitute for the uninstrumented solve time in `pta_hip_bench`. The following
single profiles used `random_1024_0.pta` on the RX 9060 XT (`gfx1200`):

| Phase | Compact edges before | Device queue and no copy |
| --- | ---: | ---: |
| Host setup | 1.25 ms | 1.31 ms |
| Allocation and upload | 1.16 ms | 1.26 ms |
| Epoch preparation | 0.76 ms | 0.42 ms |
| Load/store discovery | 0.79 ms | 0.75 ms |
| Propagation | 0.48 ms | 0.47 ms |
| Delta detection | 0.35 ms | 0.38 ms |
| Active-state readback | 0.33 ms | 0.41 ms |
| Result download | 1.21 ms | 1.40 ms |
| Result materialization | 9.94 ms | 11.22 ms |

Both runs needed 16 epochs. Moving the queue reduces preparation time, but a
scalar readback still synchronizes every epoch. The dominant measured phase
is conversion of dense result words into `std::set` answers. These are one-run
phase observations, and their small differences should not be read as stable
speedups.

## Uninstrumented results

The table compares median solve-from-parsed milliseconds. Previous compact
edge reports used five repetitions at 1,024 nodes and three at 2,048; new
reports use five at both sizes. CPU and dense HIP outputs matched in the
stress-corpus runs, while the HIP worklist passed fixed-point validation and
the exact differential suite, including concurrent multiword queue insertion.

| Nodes | Profile | Previous HIP worklist | New HIP worklist | CPU worklist |
| ---: | --- | ---: | ---: | ---: |
| 1,024 | Singletons | 0.319 | 0.323 | 0.085 |
| 1,024 | Mixed | 0.477 | 0.474 | 0.212 |
| 1,024 | Clustered | 0.628 | 0.584 | 0.266 |
| 1,024 | Scattered | 0.603 | 0.585 | 0.267 |
| 1,024 | Wide fan-out | 5.295 | 5.713 | 4.189 |
| 1,024 | Indirect growth | 1.111 | 1.079 | 0.568 |
| 2,048 | Singletons | 0.407 | 0.391 | 0.169 |
| 2,048 | Mixed | 0.691 | 0.661 | 0.364 |
| 2,048 | Clustered | 0.933 | 0.868 | 0.548 |
| 2,048 | Scattered | 0.925 | 0.886 | 0.552 |
| 2,048 | Wide fan-out | 11.334 | 11.199 | 8.553 |
| 2,048 | Indirect growth | 3.432 | 3.189 | 2.152 |

The CPU worklist remains faster on these stress profiles. A separate
three-trial run of the existing 1,024-variable random graph measured 17.45 ms
for the new HIP worklist and 21.03 ms for the CPU worklist. Its earlier
five-trial compact-edge HIP time was 18.52 ms; different trial counts and
run conditions limit that before/after comparison.

Full new reports are in
[`stress-1024-device-queue-gfx1200.json`](../benchmarks/results/stress-1024-device-queue-gfx1200.json)
and [`stress-2048-device-queue-gfx1200.json`](../benchmarks/results/stress-2048-device-queue-gfx1200.json).
The previous results are linked from [compact-edges.md](compact-edges.md).
The profile points to result materialization and selective load/store
discovery as the next measurements and optimization candidates.
