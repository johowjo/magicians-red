# Initial independent-graph throughput

The corpus generator writes 24 deterministic graphs: four shapes, three sizes
(64, 128, and 256 variables), and two replicas per size. Each shape group
therefore has six graphs. `random` uses a seeded mix of all constraints;
`chain` propagates along a long copy path; `hub` has eight sources with wide
copy fan-out; `indirect` exercises load/store edge discovery. Objects number
half the variables. The generator source fixes all seeds and graph rules.

To reproduce the measurements on the local Radeon RX 9060 XT:

```sh
nix develop
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
build/pta_corpus /tmp/pta-corpus
build/pta_batch_hip 3 8 /tmp/pta-corpus/random_*.pta
build/pta_batch_hip 3 8 /tmp/pta-corpus/chain_*.pta
build/pta_batch_hip 3 8 /tmp/pta-corpus/hub_*.pta
build/pta_batch_hip 3 8 /tmp/pta-corpus/indirect_*.pta
build/pta_batch_hip 3 8 /tmp/pta-corpus/*.pta
```

The benchmark checks every solver against the reference before timing, then
reports the median of three batch runs. These are **solve-from-parsed graphs
per second** from one run. The executable also reports parse-plus-solve rates.

| Shape | Sequential worklist | CPU pool, 4 threads | CPU pool, 8 threads | Parallel per graph, 8 threads | HIP host loop |
| --- | ---: | ---: | ---: | ---: | ---: |
| Random | 2,066 | 1,968 | 1,919 | 1,316 | 1,106 |
| Chain | 23,242 | 32,975 | 32,639 | 409 | 213 |
| Hub | 8,427 | 13,943 | 15,816 | 2,904 | 3,276 |
| Indirect | 74,064 | 103,452 | 70,598 | 4,379 | 2,986 |

The `hip_host_loop` implementation launches one independent solve after
another, with separate allocation and transfers per graph. These numbers do
not measure a GPU kernel that batches multiple graphs. The chain case is
especially unfavorable to the current bulk-synchronous HIP solver because it
requires many convergence rounds. The CPU pool can distribute whole graphs
without synchronizing their internal fixed-point iterations. The random group
does not show a CPU pool gain; with only six small graphs, thread creation and
coordination can outweigh parallel work.

In a separate mixed 24-graph run, the sequential worklist reached 7,346
solve-from-parsed graphs/s, the two-thread CPU pool 9,051 graphs/s, and the
HIP host loop 610 graphs/s. This mixes graph shapes and sizes, so the
per-shape table is more useful for locating bottlenecks.

## HIP phase profile

For the first replica at 128 variables, `pta_hip_bench FILE 3 8` reported:

| Shape | Epochs | Kernel launches | Epoch loop wall time (ms) | Upload (ms) | Download (ms) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Random | 12 | 36 | 0.452 | 0.098 | 0.048 |
| Chain | 128 | 128 | 3.876 | 0.067 | 0.050 |
| Hub | 2 | 2 | 0.061 | 0.069 | 0.050 |
| Indirect | 4 | 12 | 0.154 | 0.101 | 0.050 |

These are medians of three trials. The epoch loop includes device-to-device
copies, kernel execution, launches, and one convergence transfer per round;
it is not pure kernel time. The chain's 128 rounds dominate its solve time.
The hub has little propagation work, so transfer and host setup matter more.

The next experiment is GPU-native batching or reducing per-epoch launch and
convergence overhead. Both need comparison against the CPU worklist pool.
