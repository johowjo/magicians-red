# HIP worklist phases on accepted upstream executables

The accepted pinned full-program graphs remain small and sparse. The table
uses one diagnostic run of `build/pta_hip_worklist_profile` per input. That
tool synchronizes between phases, so these numbers identify cost locations;
they are **not** comparable to the unsynchronized benchmark latency.

| Input | Nodes | Maximum set | Epochs | Upload | Prepare | Discovery | Propagation | Delta | Active readback |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| tiny-AES-C upstream test | 2,363 | 6 | 14 | 0.291 | 0.376 | 0.331 | 0.278 | 0.271 | 0.260 |
| c-list test-basic | 1,502 | 32 | 21 | 0.279 | 0.552 | 0.538 | 0.421 | 0.408 | 0.395 |
| sc linked-list test | 949 | 6 | 14 | 0.244 | 0.366 | 0.338 | 0.274 | 0.265 | 0.243 |
| sc map example | 2,034 | 2 | 18 | 0.371 | 0.474 | 0.455 | 0.365 | 0.354 | 0.344 |

Times are milliseconds. Every phase is small per epoch, and the graph's
points-to sets contain at most six objects in three cases; c-list reaches 32.
The similar prepare, discovery, propagation, delta, and readback totals
show that synchronization and repeated phase dispatch are a large part of
these diagnostic runs. The map example's 2,034 nodes do not imply enough
pointer work to offset GPU setup. Its seven-repetition solve-from-parsed
medians are 0.231 ms for sequential CPU worklist and 1.574 ms for HIP
worklist, with exact answers.

The next useful input should have substantially more pointer propagation
per epoch and no exporter ambiguity. Reducing kernel launches on these tiny
graphs alone cannot establish a general real-program speedup without a new
held-out input and exact comparisons against the strongest CPU baseline.

Reproduce each row in the Nix dev shell with:

```sh
build/pta_hip_worklist_profile build/full-program-corpus/sc-map-example.pta
```

Replace the path with the other pinned workload paths listed in the audit
documents.
