# Held-out C library client corpus

The representation policies were developed against the synthetic stress
corpus. This separate corpus links pinned C library implementations with
closed-world clients and was measured without changing the policies. It has
three cases: tiny-AES-C with ECB, CBC, and CTR calls; heatshrink with static
allocation; and heatshrink with dynamic allocation. The clients exercise the
public APIs and pass multiple context and buffer objects through shared call
sites. They are in `tools/svf/clients/` and are part of the recorded inputs.

The source revisions, compiler flags, input hashes, exported workload hashes,
graph statistics, and full measurements are saved in
`benchmarks/results/heldout-library-clients-gfx1200.json`. The script also
writes regenerated bitcode, `pta-v1` files, and a report under
`build/heldout-corpus/`. It rejects nondeterministic exports and CPU/HIP
answer mismatches. The representation benchmark independently checks all five
HIP answers against the CPU worklist before reporting timing.

## Graphs and results

These were measured on the Radeon RX 9060 XT (`gfx1200`) with nine
un-instrumented solve-from-parsed repetitions per variant. Timings are medians
in milliseconds. The CPU worklist time comes from `pta_hip_bench`; HIP variant
times come from `pta_hip_representation_bench` in a separate process. The
`compact` column is fixed compact chunks; `card` and `occupancy` are the
adaptive policies.

| Case | Nodes | Objects | Max set | Points-to pairs | Max copy fan-out | CPU worklist | HIP dense | HIP compact | HIP card | HIP occupancy |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| AES modes client | 2,149 | 123 | 4 | 817 | 26 | 0.193 | 1.195 | 1.770 | 2.023 | 2.035 |
| Heatshrink static client | 2,524 | 235 | 3 | 941 | 19 | 0.203 | 1.591 | 2.299 | 2.627 | 2.564 |
| Heatshrink dynamic client | 2,876 | 261 | 3 | 1,065 | 19 | 0.239 | 2.018 | 2.971 | 3.323 | 3.245 |

All adaptive runs performed zero conversions because the sets contain at most
four objects. The fixed dense HIP worklist is the fastest HIP variant on all
three cases, while the CPU worklist is faster than every HIP variant. Fixed
compact chunks use less sampled logical points-to storage than dense: 120 vs
134 KiB for AES, 185 vs 316 KiB for static heatshrink, and 324 vs 449 KiB
for dynamic heatshrink. The adaptive variants use more storage than fixed
compact even without conversions because they allocate extra directories.

These results show that the current conversion thresholds do not activate on
small points-to sets and that HIP launch, allocation, and graph traversal
overhead still dominate this regime. They do **not** show whether adaptive
conversion helps real programs with larger sets. The cases are two libraries
with authored clients, not three independent production applications; the two
heatshrink variants share most source code. The exporter rejects unsupported
external calls, indirect calls, and pointer casts, and its GEP abstraction is
field-insensitive. A representative full-program corpus with larger sets and
an audited call graph remains open.

## Where HIP time goes

A warmed `pta_hip_worklist_profile` run on each case reported 16, 21, and 26
epochs, respectively. The following milliseconds are diagnostic phase totals;
timing mode synchronizes after phases, so they should not be added up or
compared directly with the uninstrumented medians above.

| Case | Epochs | Setup | Upload | Prepare | Discovery | Propagation | Delta | Active readback | Materialize |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| AES modes | 16 | 0.034 | 0.287 | 0.471 | 0.415 | 0.356 | 0.340 | 0.301 | 0.028 |
| Heatshrink static | 21 | 0.638 | 0.414 | 0.529 | 0.577 | 0.475 | 0.449 | 0.393 | 0.032 |
| Heatshrink dynamic | 26 | 0.827 | 0.487 | 0.655 | 0.739 | 0.570 | 0.564 | 0.485 | 0.059 |

Repeated epoch work and the host readback look like better optimization
targets than current-set conversion. In particular, load/store discovery
currently scans every object for every indirect constraint each epoch; these
graphs have few changed points-to facts. An active-source discovery path and
fewer per-epoch launches/readbacks are the next GPU experiments. Given the
roughly 6–8× single-solve gap from dense HIP to the CPU worklist, small kernel
parameter changes alone are unlikely to make HIP faster than CPU here.

## Reproduce

From the repository root, with the HIP-capable Nix development shell:

```sh
nix develop
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
bash tools/svf/build.sh
python3 tools/svf/heldout_corpus.py --repetitions 9
```

The script checks out the exact tiny-AES-C and heatshrink revisions already
used by the SVF frontend. First use may need network access to fetch them.
The committed JSON is the measured record; regenerated medians can vary with
GPU clocks and host load. The generated `pta-v1` files are retained in ignored
`build/` rather than committed because their source and export process are
pinned and checked by SHA-256 hashes.

A later [discovery-scheduling ablation](scheduling-ablation.md) compares the
same library clients under full-scan and active-source HIP modes. Because
these clients had already been measured, they are not untouched held-out
cases for that scheduling experiment.
