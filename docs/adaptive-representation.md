# Adaptive current-set representation

The HIP worklist now has two per-node policies for its accumulated current
points-to sets. A node stores either 256-bit allocated chunks or one dense
row. Delta and pending sets stay compact. After each delta merge, a conversion
kernel visits only nodes changed in that epoch. It runs on the same HIP stream
between propagation epochs, so no discovery or propagation kernel can read a
set while it changes representation. The initial seed is converted before the
first epoch. Promotion copies the compact chunks into a new dense row, then
frees those chunks; demotion performs the reverse operation. Different
promotion and demotion thresholds provide hysteresis. Points-to sets only
grow, so the measured runs promoted sets but did not demote any.

The two policies are deliberately simple controls:

| Policy | Promote to dense | Demote to compact |
| --- | --- | --- |
| Cardinality | At least 256 objects and at least eight 64-bit words per row | At most 128 objects |
| Occupancy | At least 64 objects, at least eight words, and occupied chunk payload at least 75% of dense row bytes | Fewer than 32 objects or occupied chunk payload at most 50% of dense row bytes |

`pta_hip_differential` checks both policies against the CPU reference on
focused cases and 300 seeded graphs. A focused 512-object case forces both
policies to promote before a load discovers an edge and backfills a dense
current set. The benchmark checks full points-to sets and induced edges
against the CPU worklist before reporting time.

## Measured comparison

The table shows median solve-from-parsed time over seven uninstrumented runs
on the Radeon RX 9060 XT (`gfx1200`). The 8,192-node inputs come from the
deterministic representation stress corpus. `adaptive_mix` has equal-size
256-object sets, half clustered and half scattered, each copied to four
sinks. The conversion count and time come from a separate instrumented run;
conversion time includes the conversion kernel launch and synchronization.

| Pattern | Fixed dense (ms) | Fixed compact (ms) | Cardinality (ms) | Occupancy (ms) | Promotions: card / occupancy |
| --- | ---: | ---: | ---: | ---: | ---: |
| Clustered | 3.367 | 2.780 | 2.836 | 2.839 | 0 / 0 |
| Scattered | 3.221 | 3.387 | 3.458 | 3.437 | 0 / 0 |
| Wide fan-out | 40.025 | 40.154 | 40.135 | 40.354 | 4,096 / 0 |
| Indirect growth | 4.239 | 3.601 | 3.715 | 3.663 | 266 / 0 |
| Adaptive mix | 4.341 | 3.834 | 3.972 | 3.976 | 320 / 160 |

On `adaptive_mix`, cardinality conversion copied 250,880 bytes in 0.378 ms;
occupancy conversion copied 163,840 bytes in 0.211 ms. The occupancy policy
correctly distinguishes equally large clustered and scattered sets, but
neither adaptive policy beats fixed compact storage in this corpus. The
policy also retains the compact directory for dense rows, which limits its
memory savings. The sampled logical points-to storage on `adaptive_mix` was
8.22 MiB for cardinality and 8.15 MiB for occupancy, versus 8.08 MiB for
fixed compact and 16 MiB for fixed dense. These figures include directories,
live chunk payloads, dense rows, and output staging; they exclude graph
buffers and allocator overhead.

To reproduce from the repository root in the Nix development shell:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
python3 benchmarks/generators/stress_corpus.py --variables 8192 --generate-only
build/pta_hip_representation_bench build/stress-corpus/8192/adaptive_mix.pta 7
```

This is an M3 comparison of two initial policies. Threshold tuning on these
training inputs would not establish a general benefit; held-out real-program
evaluation remains necessary. A sorted sparse-list representation is still
unimplemented.
