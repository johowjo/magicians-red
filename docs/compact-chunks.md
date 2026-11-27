# Fixed compact HIP chunks

The HIP worklist now has a fixed compact points-to representation. Each node
has a directory of 256-bit chunks. A directory entry is null until a kernel
inserts a fact in that object range; then the device allocates a 32-byte
chunk. The current, pending, and delta sets all use this format. Concurrent
insertions publish initialized chunks with an atomic compare-and-swap.
The delta kernel is the epoch boundary: it merges pending chunks into current,
builds the next delta, and frees consumed chunks. It retains the same active
source scheduling and dynamic-edge semantics as the dense HIP worklist.

This is a **fixed** representation. There is no dense-to-compact policy or
runtime conversion, so conversion time is zero. Allocation and freeing are
part of the measured HIP solver time. A dense output buffer is created only
after convergence to materialize the public `Result` format.

`pta_hip_differential` checks the compact result against the CPU reference on
focused cases and 300 seeded graphs, including load/store edge discovery.
The representation benchmark also compares every answer to the CPU worklist
before reporting a time. It warms each variant and reports the median of
seven solve-from-parsed runs. The table below is from the Radeon RX 9060 XT
(`gfx1200`) using the deterministic stress corpus.

| Nodes | Pattern | Dense HIP (ms) | Compact HIP (ms) | Dense PT storage | Compact PT storage |
| ---: | --- | ---: | ---: | ---: | ---: |
| 1,024 | Clustered | 0.578 | 0.633 | 256 KiB | 137 KiB |
| 1,024 | Scattered | 0.548 | 0.635 | 256 KiB | 146 KiB |
| 8,192 | Clustered | 2.909 | 2.433 | 16 MiB | 8.07 MiB |
| 8,192 | Scattered | 3.294 | 3.386 | 16 MiB | 9.13 MiB |
| 8,192 | Wide fan-out | 40.035 | 39.934 | 16 MiB | 8.13 MiB |
| 8,192 | Indirect growth | 4.258 | 3.543 | 16 MiB | 8.01 MiB |

The storage column is the maximum **sampled logical points-to storage**:
four dense matrices for the baseline; or four compact directories, live
32-byte chunk payloads, and final dense output staging. It excludes graph
buffers, device allocator metadata and reservations, and transient peaks
between sampling points. HIP free-memory readings varied with runtime and
kernel initialization, so they are not used as a comparative VRAM measure.
The compact directory alone is 4 MiB at 8,192 nodes. A sparse directory
would be needed to reduce that overhead further.

Run from the repository root in the Nix development shell:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
python3 benchmarks/generators/stress_corpus.py --variables 8192 --generate-only
build/pta_hip_representation_bench build/stress-corpus/8192/clustered.pta 7
```

The result supports testing a representation policy: compact chunks help
large sparse or clustered sets, while dense storage remains better on the
small cases. Policy thresholds and held-out real-program results remain M3
work.
