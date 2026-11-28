# Task-size propagation bucket ablation

The HIP compact worklist now has an opt-in propagation scheduler that
classifies every active source each epoch. It estimates work as current
copy-edge fan-out times the number of occupied 256-bit delta chunks, after
dynamic-edge discovery. A device classifier places sources in tiny, medium,
or large queues. The queues run the same propagation logic with 32, 64, or
256 threads per source. `rocminfo` reports a 32-lane wavefront for the
`gfx1200` GPU, so the tiny queue uses one wavefront. The existing
active-source discovery path is shared
by control and bucketed variants. Classification uses current dynamic degree
and delta occupancy; it is not a fixed label assigned when the graph loads.

This experiment uses only deterministic synthetic training graphs. It did
not time the newly eligible upstream tiny-AES-C executable. Every benchmark
solve checks exact points-to sets and induced edges against the CPU worklist;
the HIP differential suite also checks the bucketed variants against the CPU
reference on focused and 300 seeded graphs.

## Threshold training and results

The script tried tiny/medium work limits of 16/128, 32/256, and 64/512 on
five graph shapes. It selected 32/256 by the lowest geometric mean latency
ratio to the fixed active-source control, but the three ratios were close:
1.034, 1.031, and 1.034. Every candidate was slower than control on every
case. The selected limits are defaults for the opt-in bucketed solver; the
ordinary active-source solver remains the faster control.

Solve-from-parsed medians below are milliseconds on Radeon RX 9060 XT
(`gfx1200`), each the median of three campaign medians with nine solves per
campaign. `Card` uses cardinality conversion; `Occ` uses occupancy conversion.

| Synthetic case | Compact active | Compact buckets | Card active | Card buckets | Occ active | Occ buckets | Tiny/medium/large source visits |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Mixed, 1,024 nodes | 0.606 | 0.651 | 0.697 | 0.755 | 0.699 | 0.754 | 424/0/0 |
| Wide fan-out, 1,024 | 5.753 | 5.800 | 5.865 | 5.946 | 5.826 | 5.944 | 511/0/1 |
| Indirect growth, 2,048 | 3.474 | 3.586 | 3.657 | 3.764 | 3.613 | 3.742 | 265/1/0 |
| Clustered, 8,192 | 3.306 | 3.374 | 3.414 | 3.495 | 3.423 | 3.469 | 2,304/0/0 |
| Adaptive mix, 8,192 | 4.242 | 4.331 | 4.474 | 4.572 | 4.464 | 4.568 | 288/32/0 |

Full per-campaign measurements, workload hashes, conversion counts, and
diagnostic scheduling time are saved in
[`task-bucket-training-gfx1200.json`](../benchmarks/results/task-bucket-training-gfx1200.json).
An earlier 64/128/256-thread mapping is retained as
[`task-bucket-training-64-128-gfx1200.json`](../benchmarks/results/task-bucket-training-64-128-gfx1200.json).
It was also slower than the active-source control; changing the small block
widths did not alter the conclusion.
Most source visits fall into the tiny queue; large tasks are scarce. The
classifier adds a kernel, a three-count device-to-host readback, and up to
three propagation launches per epoch. It also allocates three node queues,
or `3 × vars × sizeof(Node)` bytes, plus three counters. These costs explain
why reducing threads per source did not improve complete-solve latency on
these graphs. The phase timing synchronizes after phases and is diagnostic;
the table uses uninstrumented solves.

The joint representation/scheduling variants also lose to their respective
active-source controls on all five training cases. Conversion does occur in
several cases, including 320 cardinality and 160 occupancy conversions on
adaptive mix, so this is a measured interaction rather than only a
zero-conversion comparison. The evidence does not support enabling this
bucket policy by default. It does not rule out a future scheduler that batches
several tiny sources into one block or avoids per-epoch host readback.

## Reproduce

From the repository root in the Nix development shell, after building:

```sh
python3 benchmarks/task_bucket_training.py --repetitions 9 --campaigns 3
```

The script writes generated `pta-v1` files and the report under ignored
`build/task-bucket-training/`. The benchmark also accepts a single variant
and optional thresholds, for example
`pta_hip_representation_bench graph.pta 9 compact-bucketed 32 256`.
