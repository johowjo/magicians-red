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

## Native HIP batch baseline

The native batch solver packs each graph's points-to words, edge matrix,
locations, and indirect constraints into disjoint ranges. Each epoch uses one
load-discovery launch, one store-discovery launch, and one propagation launch
for the entire batch when the corresponding work exists. A shared changed
flag ends the batch after all graphs converge. The batch differential suite
checks empty and mixed-size batches, dynamic edges, and 120 seeded batches
against the CPU reference.

The same six-graph groups gave these exploratory solve-from-parsed rates in a
new run (three-trial medians):

| Shape | CPU worklist pool, best tested | HIP native batch | HIP host loop |
| --- | ---: | ---: | ---: |
| Random | 2,984 graphs/s (4 threads) | 2,106 | 1,091 |
| Chain | 39,894 graphs/s (4 threads) | 484 | 213 |
| Hub | 15,408 graphs/s (4 threads) | 8,298 | 2,819 |
| Indirect | 111,607 graphs/s (4 threads) | 9,395 | 2,931 |

For the mixed 24-graph batch, native HIP reached 654 graphs/s versus 611 for
the HIP host loop. The shared convergence flag means the 256-node chain keeps
all graph ranges in the propagation launch until it finishes. The next
optimization should avoid scheduling converged graphs or group graphs with
similar convergence behavior. CPU worklist pools remain faster on these small
synthetic workloads.

## Active-graph compaction and larger graphs

An active-batch variant tracks one changed flag per graph. After each epoch,
it rebuilds the task ranges for graphs that changed and omits completed
graphs from later discovery and propagation launches. It preserves the input
order and passes the same differential suite as the native batch solver.
Packing and uploading task ranges each round adds overhead, so this variant
should be compared with the original native batch on each workload.

The mixed 24-graph corpus, measured with five trials, gave these
solve-from-parsed rates:

| Solver | Graphs/s |
| --- | ---: |
| CPU worklist pool, 2 threads | 9,062 |
| HIP active batch | 1,318 |
| HIP native batch | 711 |
| HIP host loop | 636 |

The active variant improves HIP throughput for this mixed corpus, where some
graphs converge much sooner than the long chains. The CPU pool still leads by
about 6.9 times.

The corpus generator also accepts an explicit variable count. These commands
create and measure larger graphs with the same deterministic shape rules:

```sh
build/pta_corpus /tmp/pta-corpus-512 512
build/pta_batch_hip 3 8 /tmp/pta-corpus-512/random_*.pta
build/pta_batch_hip 3 8 /tmp/pta-corpus-512/hub_*.pta
build/pta_corpus /tmp/pta-corpus-1024 1024
build/pta_batch_hip 3 8 /tmp/pta-corpus-1024/random_*.pta
build/pta_batch_hip 3 8 /tmp/pta-corpus-1024/hub_*.pta
```

Each row below is a two-graph group and a three-trial solve-from-parsed median.
The CPU column is the fastest measured worklist or worklist-pool thread count
from the same run. The 1024-variable random group was rerun without concurrent
GPU work.

| Variables and shape | Best CPU (graphs/s) | HIP native | HIP active | HIP host loop |
| --- | ---: | ---: | ---: | ---: |
| 512 random | 1,917 | 498 | 515 | 605 |
| 512 hub | 2,602 | 1,210 | 1,187 | 965 |
| 1024 random | 96 | 67 | 68 | 78 |
| 1024 hub | 1,306 | 483 | 479 | 444 |

HIP remains slower on these larger synthetic groups. In two-graph groups with
similar convergence lengths, active compaction generally does not recover its
per-round bookkeeping cost. These cases also show that native batching is not
automatically better than launching two independent HIP solves. The next
workload step is real-program constraint extraction; the synthetic generator
does not represent program graph distributions or establish a crossover point.

## Source-delta HIP worklist experiment

The single-graph `hip_worklist` variant maintains outgoing-edge lists and
propagates only new points-to words from active source nodes. When a load or
store discovers an edge, it also sends the source's existing points-to set
over that edge. A per-node delta kernel identifies the next active sources.
At the time of these measurements, adjacency and edge deduplication used
quadratic storage, and the host exchanged active nodes and flags each epoch.
The subsequent compact-edge and device-queue changes are documented in
[compact-edges.md](compact-edges.md) and [worklist-epochs.md](worklist-epochs.md).
One GPU block still handles each active source, which can leave work unevenly
distributed.

`pta_hip_differential` checks this variant against the CPU reference on all
focused cases and 300 seeded graphs. To reproduce representative latency
runs, use `build/pta_hip_bench FILE 5 8` inside the Nix development shell.
The following solve-from-parsed medians are in milliseconds; the second 1024
random replica used three trials.

| Graph | CPU worklist | HIP dense | HIP worklist |
| --- | ---: | ---: | ---: |
| Random 256, replica 0 | 2.272 | 1.997 | 2.014 |
| Random 512, replica 0 | 0.077 | 0.952 | 1.126 |
| Random 1024, replica 0 | 17.551 | 18.594 | 15.610 |
| Random 1024, replica 1 | 18.619 | 15.313 | 15.379 |
| Hub 1024, replica 0 | 0.999 | 2.385 | 2.047 |
| Chain 512, replica 0 | 0.184 | 27.667 | 24.134 |

The HIP worklist beats the optimized sequential CPU solver on the two tested
1024-variable random graphs, but its advantage over dense HIP is inconsistent.
On the two-graph 1024 random batch, `hip_worklist_host_loop` reached 93.5
solve-from-parsed graphs/s, close to the two-thread CPU pool's 92.8 graphs/s;
the CPU pool led on parse-plus-solve throughput, 57.6 versus 49.5 graphs/s.
These margins are small and need more trials and real-program workloads before
any general speedup claim.
