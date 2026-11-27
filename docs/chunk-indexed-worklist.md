# Chunk indexed HIP worklist experiment

The first representation experiment adds a 256-bit occupied-chunk index to
the HIP worklist. Each node has one flag per four 64-bit words. Propagation
checks the source delta's flags before reading its words; dynamic-edge
backfill checks the current set's flags. The GPU still stores all points-to
bits in dense matrices and retains the same one-block-per-active-source
scheduling. This isolates the cost and benefit of skipping empty chunks.
It is **not** a compact chunked representation or a completed M3 ablation.

`find_delta` updates the current-set index and the next epoch's delta index
after merging pending bits. Epoch boundaries separate index reads from
updates. The next index is cleared before each epoch. Initial address facts
seed both indexes. The HIP differential suite checks this path against the
reference on focused cases and 300 seeded graphs, including multiword sets
and dynamic load/store edges.

Run from the repository root in the Nix development shell:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
python3 benchmarks/generators/stress_corpus.py --variables 8192 --generate-only
build/pta_hip_representation_bench build/stress-corpus/8192/clustered.pta 7
build/pta_hip_representation_bench build/stress-corpus/8192/scattered.pta 7
```

The dedicated benchmark warms each variant, verifies its complete result
against the CPU worklist, and reports median solve-from-parsed time over
seven runs. The following measurements are from the Radeon RX 9060 XT
(`gfx1200`). Extra index bytes count three device flag matrices, in addition
to the unchanged dense points-to matrices.

| Nodes | Pattern | Dense worklist (ms) | Chunk indexed (ms) | Extra index bytes |
| ---: | --- | ---: | ---: | ---: |
| 1,024 | Clustered | 0.546 | 0.588 | 24,576 |
| 1,024 | Scattered | 0.528 | 0.585 | 24,576 |
| 8,192 | Clustered | 3.217 | 3.427 | 1,572,864 |
| 8,192 | Scattered | 3.174 | 3.441 | 1,572,864 |

The index loses on these sparse graphs. Every edge still scans the chunk
directory, and indexing adds allocations, uploads, clearing, and atomic flag
updates. A compact directory and on-demand chunk storage are needed to test
the memory-saving hypothesis in M3. These results give a fixed scheduling
control for that implementation; they do not justify enabling this index by
default.
