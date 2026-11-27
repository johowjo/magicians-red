# Adaptive current and delta representation

The HIP worklist has two per-node policies for accumulated current sets and
the delta read by propagation and indirect-edge discovery. Each may use
256-bit allocated chunks or one dense row. Pending sets stay compact. After
each delta merge, conversion kernels visit only nodes changed in that epoch.
They run on the same HIP stream between propagation epochs, so no reader can
observe a set during conversion. The initial seed is converted before the
first epoch. Promotion copies compact chunks into a new dense row and frees
the chunks. Current sets can demote with hysteresis; delta sets are rebuilt
from compact pending chunks each epoch and released after use.

The two representation policies are deliberately simple controls:

| Policy | Promote to dense | Demote to compact |
| --- | --- | --- |
| Cardinality | At least 256 objects and at least eight 64-bit words per row | At most 128 objects |
| Occupancy | At least 64 objects, at least eight words, and occupied chunk payload at least 75% of dense row bytes | Fewer than 32 objects or occupied chunk payload at most 50% of dense row bytes |

Delta promotion also requires at least eight outgoing edges or use as a
load/store pointer. This avoids copying one-epoch deltas at sinks whose bits
will not be read again. Dynamic edges count toward the outgoing degree.

`pta_hip_differential` checks both policies against the CPU reference on
focused cases and 300 seeded graphs. A focused 512-object case requires both
current and delta promotion before a load discovers an edge and backfills a
dense current set. The benchmark checks full points-to sets and induced edges
against the CPU worklist before reporting time.

## Measured comparison

The following historical table shows current-set-only median solve-from-parsed time over seven uninstrumented runs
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

## Delta-set experiment

The next table uses the same 8,192-node corpus after adding delta conversion.
Each figure is a median of seven uninstrumented solves; the fixed variants were
remeasured in the same run. Conversion counts include current and delta sets.
The extra two dense-row directories add 128 KiB to the adaptive variants.

| Pattern | Fixed dense (ms) | Fixed compact (ms) | Cardinality (ms) | Occupancy (ms) | Conversions: card / occupancy |
| --- | ---: | ---: | ---: | ---: | ---: |
| Clustered | 3.456 | 3.162 | 3.306 | 3.192 | 0 / 0 |
| Scattered | 3.609 | 3.792 | 3.933 | 3.929 | 0 / 0 |
| Wide fan-out | 42.845 | 43.117 | 43.437 | 43.402 | 4,097 / 0 |
| Indirect growth | 4.664 | 4.097 | 4.335 | 4.180 | 523 / 0 |
| Adaptive mix | 4.475 | 4.096 | 4.360 | 4.352 | 320 / 160 |

Without the reader check, delta promotion doubled conversion counts on
`adaptive_mix` (640 cardinality, 320 occupancy) and copied 501,760 and
327,680 bytes respectively. With the check, its four-edge sources retain
compact deltas; the conversion counts return to the current-only values.
`wide_fanout` promotes just the heavily read source delta instead of all
4,096 sink deltas, though the current-set policy still promotes the sinks.
No adaptive variant clearly improves on the faster fixed representation
across these workloads. This corpus contains synthetic graphs only; it cannot
establish a policy that generalizes to real programs. Additional threshold
tuning on these same inputs would overfit the comparison.

To reproduce from the repository root in the Nix development shell:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
python3 benchmarks/generators/stress_corpus.py --variables 8192 --generate-only
build/pta_hip_representation_bench build/stress-corpus/8192/adaptive_mix.pta 7
```

This is an M3 comparison of two initial policies. Representative full-program
evaluation remains necessary. A sorted sparse-list representation is still
unimplemented.

The later [held-out library-client evaluation](heldout-corpus.md) found only
3–4 objects per set and zero adaptive conversions across three pinned C
cases. It tests the sparse regime, but does not resolve whether conversion
helps programs with larger points-to sets.
