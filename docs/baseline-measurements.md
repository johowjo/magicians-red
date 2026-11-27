# Initial baseline measurements

These are exploratory single-graph latency measurements on the local Radeon
RX 9060 XT, using the pinned Nix development shell. They are not crossover or
throughput claims. Each row is the median of seven runs after a correctness
check and warm-up. The input is generated deterministically:

```sh
nix develop
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
build/pta_gen /tmp/pta-baselines.pta 314159 300 200 300
build/pta_hip_bench /tmp/pta-baselines.pta 7 8
```

The generator arguments are seed, variable count, object count, and maximum
constraints per kind. The benchmark limits parallel CPU runs to eight threads.
One run produced these solve-from-parsed medians:

| Solver | Threads | Solve time (ms) | End-to-end (ms) |
| --- | ---: | ---: | ---: |
| Reference | 1 | 1.301 | 1.419 |
| Dense worklist CPU | 1 | 0.173 | 0.288 |
| Parallel CPU | 1 | 0.267 | 0.388 |
| Parallel CPU | 2 | 0.429 | 0.572 |
| Parallel CPU | 4 | 0.503 | 0.635 |
| Parallel CPU | 8 | 0.724 | 0.835 |
| Fixed dense HIP | GPU | 1.313 | 1.414 |

For HIP, the same run reported median host setup 0.005 ms, allocation
0.003 ms, upload 0.111 ms, epoch loop 0.989 ms, download 0.061 ms, and result
materialization 0.074 ms. Convergence took 21 epochs. The loop's wall time
includes host-controlled synchronization and convergence checks, so it cannot
be interpreted as kernel time. These results suggest that fixed-point round
overhead matters on this small workload. A larger workload corpus and a
separate batched-throughput measurement are needed before choosing adaptive
representation or scheduling thresholds.
