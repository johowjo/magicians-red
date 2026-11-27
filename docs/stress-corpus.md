# Representation stress corpus

`benchmarks/generators/stress_corpus.py` generates seven deterministic `pta-v1`
graphs at each requested size. It checks the exact CPU reference and HIP dense
answers, then runs `pta_hip_bench`, which checks fixed-point validity before
timing. The generator uses no random state. The generated workloads and complete
reports go under ignored `build/stress-corpus/<variables>/`; the measured
reports from this host are committed in `benchmarks/results/`.

Run from the repository root inside the pinned development shell:

```sh
nix develop
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
python3 benchmarks/generators/stress_corpus.py --variables 1024 --repetitions 5
python3 benchmarks/generators/stress_corpus.py --variables 2048 --repetitions 3
```

Each graph has half as many objects as variable nodes. Object `o` is stored at
node `objects + o`. The profiles isolate these situations:

| Profile | Construction |
| --- | --- |
| `singletons` | One distinct object per seeded node; no propagation edges. |
| `mixed` | Sources with sets of 1, 4, 32, and 256 objects, each copied once. |
| `clustered` | 32-object sets with adjacent IDs, each copied to eight sinks. |
| `scattered` | Same cardinalities and copy graph, with IDs spread across the object range. |
| `wide_fanout` | A 256-object set copied to nearly every low-numbered node. |
| `indirect_growth` | Load/store constraints discover many copy edges after address seeds propagate. |
| `adaptive_mix` | Equal-size 256-object sets alternate between clustered and scattered IDs, then copy to four sinks. |

These profiles exercise different set sizes and graph behavior without claiming
to mimic source-program distributions. `clustered` and `scattered` provide a
controlled comparison for future chunked storage. The saved reports include
constraint counts, set-size histograms, density, occupied 64-bit words, induced
edges, storage estimates, CPU/HIP times, and HIP epoch counts.

## Measured behavior

The historical table covers the original six profiles and gives median
solve-from-parsed times in milliseconds on the Radeon RX 9060 XT (`gfx1200`).
The 1,024-node run used five repetitions; the 2,048-node run used three. All
six CPU/HIP answers matched at both sizes. Results for the newer `adaptive_mix`
profile are in [adaptive-representation.md](adaptive-representation.md).

| Nodes | Profile | PT pairs | Max set | Occupied words | Induced edges | CPU worklist | HIP dense | HIP worklist |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1,024 | Singletons | 512 | 1 | 512 | 0 | 0.067 | 1.181 | 1.436 |
| 1,024 | Mixed | 3,840 | 256 | 476 | 0 | 0.172 | 3.225 | 1.633 |
| 1,024 | Clustered | 9,216 | 32 | 288 | 0 | 0.269 | 1.643 | 1.734 |
| 1,024 | Scattered | 9,216 | 32 | 2,304 | 0 | 0.268 | 1.634 | 1.721 |
| 1,024 | Wide fan-out | 131,072 | 256 | 2,048 | 0 | 3.682 | 6.311 | 6.615 |
| 1,024 | Indirect growth | 17,664 | 128 | 276 | 1,152 | 0.560 | 2.358 | 2.226 |
| 2,048 | Singletons | 1,024 | 1 | 1,024 | 0 | 0.173 | 6.387 | 21.989 |
| 2,048 | Mixed | 7,680 | 256 | 954 | 0 | 0.367 | 7.860 | 19.247 |
| 2,048 | Clustered | 18,432 | 32 | 576 | 0 | 0.544 | 8.012 | 19.547 |
| 2,048 | Scattered | 18,432 | 32 | 9,216 | 0 | 0.558 | 8.456 | 20.468 |
| 2,048 | Wide fan-out | 262,144 | 256 | 4,096 | 0 | 8.694 | 18.574 | 31.447 |
| 2,048 | Indirect growth | 68,096 | 256 | 1,064 | 2,304 | 2.137 | 12.773 | 21.520 |

At 2,048 nodes, the two 32-object profiles have identical points-to pair
counts, but scattered IDs occupy 16 times as many 64-bit words. The fixed
dense HIP solver takes roughly the same time on both, as its bitset footprint
does not depend on object placement. Indirect growth creates 2,304 distinct
copy edges at that size and converges in three HIP epochs.

One points-to matrix uses 262,144 bytes in dense 64-bit bitsets at 2,048
nodes. An immutable final CSR encoding with 32-bit offsets and object IDs
would use 12,292 bytes for `singletons`, 81,924 for `clustered`, and 1,056,772
for `wide_fanout`. These are answer-storage estimates, not GPU allocation or
update costs. They show why a single sparse format is unlikely to fit every
set distribution.

The optimized CPU worklist is faster on all twelve runs. This corpus supplies
training cases for fixed sparse/chunked implementations and representation
thresholds. Final performance claims need separate held-out workloads,
including larger source-program graphs.
