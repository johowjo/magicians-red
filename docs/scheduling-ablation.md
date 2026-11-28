# Active-source discovery scheduling ablation

The compact HIP worklist previously scanned every object for every load and
store constraint in every epoch. The active-source mode indexes these
constraints by pointer node, maintains a device queue of changed pointer
nodes, and launches discovery only for those nodes. Blocks divide each
pointer's constraints into object tiles so a large delta does not serialize
inside one block. Dynamic-edge insertion and backfill use the same function
as the full-scan control. The mode is available with fixed compact storage
and with both adaptive representation policies.

`pta_hip_differential` checks the new variants against the CPU reference on
focused cases and 300 seeded graphs. Each benchmark invocation checks exact
points-to sets and induced edges against the CPU worklist. The scheduling
ablation generator saves workload hashes and full timing data in
[`scheduling-ablation-gfx1200.json`](../benchmarks/results/scheduling-ablation-gfx1200.json).

## Results

The table gives solve-from-parsed milliseconds on the Radeon RX 9060 XT
(`gfx1200`). Each value is the median of three campaign medians; each campaign
has nine uninstrumented solves. The JSON retains all campaign medians.
`Scan` is the old full-object discovery, and `active` is source-indexed
discovery. The same compact current/delta implementation is used within each
representation pair.

| Workload | Compact scan | Compact active | Cardinality scan | Cardinality active | Occupancy scan | Occupancy active |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| AES modes client | 1.816 | 1.676 | 2.073 | 1.910 | 2.028 | 1.932 |
| Heatshrink static client | 2.307 | 2.157 | 2.622 | 2.405 | 2.571 | 2.433 |
| Heatshrink dynamic client | 2.888 | 2.611 | 3.224 | 2.889 | 3.130 | 2.952 |
| Indirect growth, 1,024 nodes | 1.211 | 1.270 | 1.307 | 1.374 | 1.317 | 1.367 |
| Indirect growth, 2,048 nodes | 3.457 | 3.517 | 3.613 | 3.733 | 3.562 | 3.636 |
| Indirect growth, 8,192 nodes | 4.083 | 4.114 | 4.291 | 4.717 | 4.168 | 4.543 |
| Clustered, 8,192 nodes; no indirect constraints | 3.158 | 3.243 | 3.263 | 3.357 | 3.268 | 3.362 |

Active discovery improves fixed compact latency by about 6–10% on the three
library clients. It does not improve the synthetic indirect-growth cases;
its extra indexing and queue work outweigh reduced discovery work there.
The no-indirect control measures overhead without any discovery benefit.

Cardinality representation converted 523 sets on the 2,048- and 8,192-node
indirect cases under both schedules. At 8,192 nodes, combining cardinality
conversion and active discovery took 4.717 ms, versus 4.291 ms for cardinality
with full scan and 4.083 ms for fixed compact with full scan. Occupancy made
zero conversions on these workloads. All three library clients also made zero
conversions, so their results isolate scheduling overhead rather than a true
representation/scheduling interaction. The current joint policy does not
outperform either fixed compact or the fastest fixed dense HIP worklist on
this corpus.

Instrumented discovery time falls substantially with active scheduling (for
example, 0.425 to 0.039 ms on AES and 0.129 to 0.057 ms on 8,192-node
indirect growth), but those phase timings synchronize after kernels and are
diagnostic only. The complete solve medians are the performance result. The
active variant also allocates two node-offset arrays and two active-pointer
queues; the reported logical points-to storage excludes these scheduling
structures.

The library clients were measured before this scheduling design, so they are
not untouched held-out data for the scheduling experiment. They remain
separate from the synthetic representation-training corpus. A new,
representative full-program corpus is needed for a general scheduling claim,
and task-size buckets from the development plan remain unimplemented. These
results support a narrower conclusion: reducing discovery work helps the
small, sparse library graphs, but its bookkeeping can erase the gain on
other shapes.
The subsequent [frozen upstream executable audit](full-program-corpus.md)
found four candidate programs. Narrow external-call handling made the
tiny-AES-C upstream test eligible; it was subsequently timed under the
[frozen final evaluation](final-evaluation.md).

## Reproduce

Build in the Nix development shell, generate the library clients as described
in [heldout-corpus.md](heldout-corpus.md), then run:

```sh
python3 benchmarks/scheduling_ablation.py --repetitions 9 --campaigns 3
```

The script generates its deterministic stress inputs and writes its report
under `build/scheduling-ablation/`. It requires the built
`pta_hip_representation_bench` target and the exported library workloads.
