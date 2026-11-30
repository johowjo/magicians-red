# Adaptive GPU Points-to Analysis — Development Plan

## 1. Project overview

**Working title:** Adaptive GPU Constraint Propagation for Andersen-Style Points-to Analysis

**Goal:** Build a correct, flow-insensitive, inclusion-based points-to solver and demonstrate that a parallel implementation improves solver performance on at least one unmodified real software input. Investigate whether **jointly adapting points-to set representation (B)** and **GPU task scheduling (D)** contributes to that improvement, and measure throughput, memory consumption, and robustness across diverse constraint graphs.

**Target implementation:** C++20 + HIP on AMD GPU, with CPU reference and optimized multicore CPU baselines. Use LLVM/SVF as an *optional frontend* after the solver and workload format are stable. The project does not depend on rustc.

**Primary research question:** Can representation-aware GPU scheduling outperform fixed-representation and fixed-scheduling GPU solvers across real-world workloads, and when does it outperform a strong multicore CPU baseline?

### Success criteria

1. Exact points-to results matching a trusted reference for all supported constraints.
2. Reproducible real-program and synthetic benchmarks, with published workload characteristics.
3. Independent ablations for representation adaptation, scheduling adaptation, and their combination.
4. Measurements of solver-only and end-to-end costs, including conversion, transfers, initialization, and memory use.
5. A repeatable, exact-answer speedup by a parallel solver on at least one
   unmodified real software input against the fastest measured sequential CPU
   solver. Report the strongest multicore CPU result alongside HIP so the GPU
   contribution is clear. Measure solve-from-parsed and parse-plus-solve time.
   Freeze workload selection and tuning before final timing; save all repeated
   campaigns, including losses. Synthetic wins alone do not satisfy this gate.

The real-input speedup is the project's target outcome, not an established
result. If the measured solvers do not achieve it, the target remains unmet;
an accurate negative report is still possible but does not fulfill this goal.

### Non-goals

- Full flow-sensitive, context-sensitive, or field-sensitive pointer analysis.
- Building a compiler frontend from scratch.
- Replacing LLVM/SVF's production analyses.
- Claiming novelty solely from implementing known GPU propagation or hybrid sets.

## 2. Scope and semantic contract

Use an abstract, flow-insensitive Andersen constraint language over pointer variables `V` and abstract objects `O`:

| Constraint | Input notation | Meaning |
| --- | --- | --- |
| Address-of | `addr(p, o)` | `o ∈ PT(p)` |
| Copy | `copy(q, p)` | `PT(q) ⊆ PT(p)` |
| Load | `load(q, p)` | For each `o ∈ PT(q)`, add inclusion edge `o → p` |
| Store | `store(p, q)` | For each `o ∈ PT(p)`, add inclusion edge `q → o` |

For load/store, abstract objects must be modeled as addressable locations capable of holding pointer values; define a uniform node-ID namespace or an explicit object-to-location mapping. This distinction is essential for correct indirect constraints.

**Solver invariant:** Starting from address-of seeds, repeatedly apply monotone constraints to compute the **least fixed point**. New load/store discoveries add inclusion edges; adding an edge must immediately account for any points-to elements already present at its source. Deduplicate edges and points-to insertions. Use set equality, not iteration counts, for correctness.

### Exclusions and assumptions

- Initially assume no casts, pointer arithmetic, function pointers, unknown external calls, or field offsets.
- Treat each allocation/global as a distinct abstract object.
- Later, frontend extraction must document how unsupported IR constructs are conservatively modeled or rejected. Never silently omit constraints while claiming sound analysis of a whole program.
- Define whether the analysis is whole-program and how external/library code is represented.

## 3. Architecture

```text
C/C++ program / LLVM IR
          │
     optional SVF adapter
          │
          ▼
    Constraint workload ───► Validator + statistics
          │
          ├──► Sequential CPU reference ───► Expected PT sets
          ├──► Multicore CPU solver
          └──► HIP solver
                   ├── fixed dense baseline
                   ├── adaptive representation (B)
                   ├── adaptive scheduling (D)
                   └── joint adaptive solver (B+D)
          │
          ▼
     Differential checker + benchmark harness
```

**Separation of concerns:** The frontend produces semantic constraints. Each solver constructs its own internal representation and uses the *same input file*. Keep input parsing and graph preprocessing outside solver-only timings; include them in end-to-end timings.

## 4. Workload format

Implement a versioned binary format and an easy-to-debug text format. Include:

- Version, endianness, number of variable nodes and abstract objects.
- Object-to-location-node mapping and address-of seed pairs.
- Copy, load, and store constraints as pairs of node IDs.
- Optional labels for debugging and provenance (source function/module).
- Checksums and bounds validation; deterministic node numbering.

For the first iteration, a simple text representation is sufficient:

```text
pta-v1
vars 4
objects 2
location 0 2
location 1 3
addr 0 0
copy 0 1
load 0 1
store 1 0
```

This is **illustrative**: freeze exact indexing, node kinds, and load/store operand conventions in a schema document and tests before relying on it. Convert to a compact binary/CSR-like representation after correctness is established.

**Statistics:** node count, edge count, constraint-type distribution, degree histograms, SCC sizes, points-to cardinality histograms, density/chunk occupancy, and number of dynamic edges discovered.

## 5. Baselines

### 5.1 Sequential reference

- C++20 deterministic worklist solver with an uncomplicated set representation (e.g., `std::vector<uint64_t>` dense bitsets for manageable workloads, or sorted sets when memory demands).
- Support all four constraints and dynamic edge creation.
- Verify fixed-point stability with an additional full constraint scan.
- Unit tests for cycles, empty sets, duplicate edges, load/store chains, self-loops, and propagation after a late-added edge.
- Use this implementation as the correctness oracle, not as the only performance comparator.

### 5.2 Optimized multicore CPU baseline

- Implement a parallel CPU solver (C++ threads/TBB/OpenMP; choose one and document it).
- Batch independent graphs first; optionally parallelize one large graph with synchronized worklists.
- Report thread count, scaling, and synchronization overhead.
- Include a strong sequential optimized baseline (not just an intentionally naive reference).

### 5.3 Fixed GPU baseline

- HIP kernel(s) using dense bitsets and a fixed execution mapping.
- Start with a correctness-first bulk-synchronous iteration, host-controlled convergence, and a deterministic worklist or changed flag.
- Implement load/store dynamic edge generation correctly, initially with a simpler staged approach.
- Compare single-graph execution against batching many independent graphs.
- Capture kernel launches, transfers, allocation costs, and peak VRAM.

## 6. Optimization B — Adaptive points-to representations

Implement and benchmark:

1. **Sparse sorted arrays** for tiny sets. Favor compact storage and efficient iteration; account for insertion/merge cost.
2. **Chunked bitsets** for clustered IDs. Use fixed-size chunks with a directory of present chunks; evaluate chunk widths (e.g., 256/512/1024 bits).
3. **Dense bitsets** for large sets with efficient wordwise OR and atomic OR where needed.

### Conversion and concurrency

- Define a common API: `contains`, `insert`, `union_delta`, `iterate`, `cardinality`, and `memory_bytes`.
- Maintain per-set metadata (representation tag, size, capacity, version).
- Avoid unsafe concurrent conversion: begin with **epoch-boundary conversion** after synchronization; later investigate concurrent conversion only if profiling justifies it.
- Avoid repeated thrashing using hysteresis (different promote/demote thresholds).
- Record conversion frequency, bytes copied, allocation overhead, and time spent converting.
- Explore object-ID reordering/clustering as a **separate controlled experiment** because it changes chunked-bitset effectiveness.

### Policies to compare

- Fixed sparse / fixed chunked / fixed dense.
- Cardinality-only threshold policy.
- Occupancy- and memory-aware policy.
- Measured-cost policy using recent union and update statistics.

## 7. Optimization D — Adaptive GPU scheduling

Classify propagation work using representation, source delta size, destination size, and graph fan-out. Start with separate device queues or buckets:

| Class | Candidate execution mapping | Typical work |
| --- | --- | --- |
| Tiny | One lane/task | Small sparse insertion or copy |
| Medium | Sub-wavefront or wavefront/task | Medium sparse/chunked unions |
| Large | Workgroup/task | Dense wordwise OR |
| Very large | Split into tiled tasks | High-cardinality sets or high fan-out |

AMD hardware wavefront width and supported HIP execution behavior must be queried, not assumed. Benchmark mapping choices on the actual GPU.

### Scheduling variants

- One fixed mapping for all tasks.
- Static bucket thresholds from microbenchmarks.
- Online cost model using set sizes, representation, delta size, fan-out, and measured cost.
- Joint representation-aware scheduling policy.

### Correctness and termination

- Prefer epoch/bulk-synchronous processing initially.
- Ensure dynamic edges and new set elements are not lost between epochs.
- Use atomic insertion/OR or exclusive ownership where required.
- Implement a reliable global termination test: no pending deltas, no newly discovered edges, no queued tasks, and no in-flight updates.
- Persistent kernels and asynchronous work stealing are stretch goals, not prerequisites.

## 8. Joint B+D design

The central hypothesis is that optimal execution mapping depends on *both* graph work and set representation. For example, a sparse-list merge and dense bitwise OR with the same cardinality may require different mappings.

Compare policies:

- `FixedDense + FixedSchedule` (GPU baseline)
- `AdaptiveRep + FixedSchedule` (B)
- `FixedDense + AdaptiveSchedule` (D)
- `AdaptiveRep + AdaptiveSchedule` (B+D)
- Optional `AdaptiveRep + RepUnawareSchedule` to isolate the value of **joint** decisions.

Do not tune and evaluate on the same workload corpus. Use held-out programs or graph families to test generalization.

## 9. Frontend and realistic workloads

### Phase 1: Synthetic and hand-written constraints

- Generate graphs with controlled size, copy-edge fan-out, SCC structure, load/store density, and set-cardinality distribution.
- Include adversarial cases: one giant set, many tiny sets, hub nodes, long chains, cycles, and dynamic-edge explosions.
- Seed and record all randomness.

### Phase 2: LLVM/SVF integration

- Pin a tested LLVM/SVF revision and document its build dependencies.
- Investigate SVF's constraint graph and points-to APIs; write a small adapter that exports **semantic constraints**, not SVF's computed answers.
- Validate adapter output on tiny C/C++ programs where expected points-to sets are hand-checkable.
- Select representative open-source programs and record the exact source revisions and build commands.
- Cross-check against SVF where the analysis configuration and abstraction match; otherwise explain semantic differences.
- Do not assume SVF's graph is a drop-in implementation of the simplified format; verify treatment of field sensitivity, external functions, and indirect calls.

The C-only extraction milestone, field-insensitive GEP handling, unsupported
cases, pinned small examples, and larger library-unit measurements are in
[svf-frontend.md](svf-frontend.md). A representative full-program corpus with
client call graphs and a broader semantic audit remain open.

The deterministic cardinality, locality, fan-out, and indirect-edge stress
families and their CPU/HIP measurements are in
[stress-corpus.md](stress-corpus.md). These are training workloads for the
representation and scheduling experiments, with held-out evaluation still
required.
The [held-out C library client corpus](heldout-corpus.md) evaluates current
representations on pinned AES and heatshrink implementations plus explicit
clients. These runs have only 3–4 objects in their largest points-to sets, so
a broader full-program corpus is still needed to evaluate conversion on real
large sets.
The [frozen upstream executable audit](full-program-corpus.md) predeclares
four unmodified full-program candidates and records exact exporter outcomes.
Narrow external-call handling now accepts tiny-AES-C's upstream test program;
the other three candidates still fail on unsupported C library calls. The
[frozen full-program evaluation](final-evaluation.md) measures that one
accepted executable across CPU and HIP variants; broader program coverage
remains open.

The HIP worklist now uses compact static and dynamic edge storage instead of
quadratic edge arrays. Its exact correctness checks, storage calculations, and
before/after stress measurements are in [compact-edges.md](compact-edges.md).
The device active queue, no-copy epoch update, phase profile, and new stress
measurements are in [worklist-epochs.md](worklist-epochs.md).

## 10. Correctness strategy

1. **Unit tests:** Each constraint type and composition, cycles, duplicate inputs, empty graphs, self-copy, and late edge insertion.
2. **Differential tests:** Compare exact points-to sets for every node across reference, CPU parallel, and all GPU variants.
3. **Randomized tests:** Generate many small graphs; run all solvers and shrink failures to minimal cases.
4. **Metamorphic tests:** Reordering/duplicating constraints must not change results; adding constraints cannot remove points-to relationships.
5. **Fixed-point check:** Independently verify that every constraint is satisfied by the final output.
6. **Concurrency stress:** Repeat under different task orders, queue sizes, and thread/workgroup counts.
7. **Memory safety:** Validate indices/capacities and use available HIP debugging/profiling tools.

All benchmark results must come from versions that pass correctness checks.

## 11. Benchmark methodology

### Measurements

- Solver-only wall time (preprocessed workload already resident where applicable).
- End-to-end wall time (parse, preprocessing, allocations, host-device transfers, solve, result retrieval).
- Peak host RAM and GPU VRAM.
- GPU kernel time, number of launches, queue occupancy, idle time, contention, and representation-conversion overhead.
- Number of propagation tasks, successful insertions, dynamic edges, and fixed-point epochs.
- Speedup relative to optimized sequential CPU, multicore CPU, and fixed GPU baseline.

### Controls

- Warm up GPU and CPU; perform repeated trials and report median and dispersion.
- Pin compiler/toolchain, GPU driver/ROCm version, clocks/power settings where feasible, and CPU thread counts.
- Avoid comparing GPU batched throughput to CPU single-graph latency without clearly labeling the metric.
- Compare both **latency** for one graph and **throughput** for many graphs.
- Use held-out workloads for final claims; document any failed runs or out-of-memory cases.
- Provide a performance breakdown to identify whether transfers, allocations, scheduling, or actual propagation dominate.

### Hypotheses

- H1: Hybrid representations reduce memory use and/or solver time on workloads with heterogeneous set sizes.
- H2: Workload-aware scheduling reduces idle time and improves GPU throughput on skewed task distributions.
- H3: Joint B+D outperforms either adaptation alone on at least some held-out workload classes.
- H4: GPU benefit depends strongly on graph size, batching, and load/store density; there may be regimes where multicore CPU remains superior.

## 12. Repository layout

```text
adaptive-gpu-pta/
├── CMakeLists.txt
├── CMakePresets.json
├── README.md
├── LICENSE
├── docs/
│   ├── DEVELOPMENT_PLAN.md
│   ├── constraint-format.md
│   ├── semantics.md
│   ├── architecture.md
│   └── experiments.md
├── include/pta/
│   ├── constraints.hpp
│   ├── solver.hpp
│   └── result.hpp
├── src/
│   ├── common/          # parser, validator, graph statistics
│   ├── cpu/             # reference and parallel baselines
│   ├── hip/             # kernels, sets, queues, scheduler
│   └── frontend/        # optional SVF adapter
├── tests/
│   ├── unit/
│   ├── differential/
│   └── fuzz/
├── benchmarks/
│   ├── generators/
│   ├── workloads/
│   ├── scripts/
│   └── results/
└── third_party/         # pinned external dependencies
```

## 13. Timeline (8 weeks; adjust to course deadline)

| Week | Deliverables | Exit criterion |
| --- | --- | --- |
| 1 | Freeze semantics/schema; toolchain + HIP smoke test; test generator | Simple constraints parse; HIP kernel runs |
| 2 | Sequential reference + tests + verifier | Randomized small-graph tests pass |
| 3 | Fixed dense HIP solver + CPU performance baseline | Exact agreement on all supported constraints |
| 4 | Profiling, batch mode, synthetic workload suite | Bottlenecks identified; reproducible baseline |
| 5 | Sparse/chunked/dense representations + conversion | B ablation passes correctness and memory checks |
| 6 | Task bucketing + adaptive scheduling | D ablation passes correctness and profiling |
| 7 | Joint B+D, tuning on training workloads; optional SVF adapter | All variants comparable on held-out cases |
| 8 | Final evaluation, report, plots, demo, code cleanup | Reproducible figures and defensible conclusions |

**Schedule risk:** If SVF integration or load/store dynamic-edge handling is unexpectedly difficult, prioritize correctness of the complete four-constraint solver over adding more optimization variants.

## 14. Milestone acceptance checklist

### M0 — Environment
- [x] HIP smoke test runs on target AMD GPU.
- [x] Exact toolchain/ROCm versions recorded.
- [x] CMake/CTest and CPU benchmark harness operational.

### M1 — Correct reference
- [x] Four constraint types implemented.
- [x] Dynamic edges and late propagation verified.
- [x] Randomized tests and independent fixed-point verifier pass.

### M2 — Comparable baselines
- [x] Optimized sequential and multicore CPU baselines measured on an initial seeded workload; broader profiling remains.
- [x] Dense HIP solver passes differential tests.
- [x] Single-graph latency, independent-graph throughput, and parse-plus-solve measurements separated; native and active-graph GPU batching measured through 1024 variables.

### M3 — Representation adaptation (B)
- Initial dense-storage, chunk-indexed traversal control measured; see
  [chunk-indexed worklist experiment](chunk-indexed-worklist.md). It does not
  yet provide compact chunk storage or representation conversion.
- Fixed on-demand compact HIP chunks implemented and measured; see
  [compact chunk experiment](compact-chunks.md). Adaptive conversion and
  policy comparisons are described in the
  [adaptive representation experiment](adaptive-representation.md).
- [ ] Sparse, chunked, dense sets implemented and tested.
- [x] Epoch-boundary compact/dense conversion is race-free and measured.
- [x] Cardinality and occupancy adaptive policies compared on the stress corpus.
- [x] Current and reader-aware delta conversion compared with fixed HIP
  representations; neither adaptive policy wins consistently on the synthetic
  corpus (see [adaptive representation experiment](adaptive-representation.md)).

### M4 — Scheduling adaptation (D)
- [x] Tiny/medium/large propagation task classes implemented as an opt-in
  per-epoch bucket scheduler; see [task-bucket ablation](task-bucket-scheduling.md).
- [x] Fixed active-source propagation vs adaptive task buckets compared on
  synthetic training graphs; the bucketed path is slower on all measured
  cases, so it remains opt-in.
- [ ] GPU scheduling overhead profiled.
- [x] Full-scan and active-source indirect discovery compared under fixed
  compact and two adaptive representations on synthetic and library-client
  workloads; see [scheduling ablation](scheduling-ablation.md).

### M5 — Final research result
- [ ] Parallel solver speedup demonstrated on an unmodified real software
  input under success criterion 5. Current real-input results favor the CPU;
  synthetic HIP wins do not satisfy this gate.
- [ ] Full ablation matrix completed.
- [x] Initial representation × discovery-scheduling ablation saved with
  repeat-campaign medians; see [scheduling ablation](scheduling-ablation.md).
- [x] Synthetic representation × task-bucket scheduling ablation saved;
  see [task-bucket ablation](task-bucket-scheduling.md).
- [x] One frozen, held-out full-program evaluation completed; its single-case
  scope is explicit in [final evaluation](final-evaluation.md).
- [x] Frozen upstream executable eligibility audit saved, including rejected
  cases and unresolved symbols; see [full-program corpus](full-program-corpus.md).
- [x] Independent `sc` upstream executable audit screened 22 pinned tests
  and one example; three export with exact CPU/HIP answers, and the two
  benchmarked cases favor the CPU worklist; see
  [independent `sc` audit](independent-sc-audit.md).
- [x] Accepted real-input HIP worklist phase profile saved; 14–21 short
  epochs leave setup and dispatch costs dominant at current graph sizes;
  see [real-workload phase profile](real-workload-phase-profile.md).
- [x] Larger upstream executable screen found an exact-answer 4,394-node
  uthash test with 12,424 points-to pairs; HIP worklist remains slower than
  sequential CPU worklist (1.836 vs 1.155 ms). See
  [larger upstream audit](larger-upstream-audit.md).
- [x] Fixed 21-executable crossover screen across four pinned repositories:
  six exported with exact CPU/HIP answers, all from uthash, and HIP lost to
  the fastest sequential CPU solver on all six. See
  [crossover screen](crossover-screen.md).
- [x] Pinned and built two programs from the published GPU points-to suites,
  Vim 7.3 and Python 2.7.3. Their whole-program LLVM bitcode currently fails
  the strict exporter at documented constructs; neither has a valid solver
  input or timing yet. See [published program inputs](published-program-inputs.md).
- [x] Guarded frontend follow-up supports literal `fprintf`, process
  termination, and scalar pointer differences; Python now stops at `strncpy`,
  and Vim at a numeric default stored in a pointer-typed field. Neither is yet
  a valid solver input.
- [x] Whole-module exporter audit records currently rejected IR sites for
  pinned Python and Vim bitcode. Read-only string-call models reduced reachable
  Python to 4,605 sites and Vim to 2,197; strict export still rejects both.
  See [published program inputs](published-program-inputs.md).
- [x] Located the original GPU solver archive with Vim/Python constraint
  graphs, HCD data, and saved solutions. Fetched hash-checked files and made
  explicit field-insensitive `pta-v1` projections of the initial graphs.
  These derived workloads have 246,944 and 92,599 variables respectively;
  full solver equality and timing remain open.
- [x] Reconstructed the exact post-HCD archived graph semantics on CPU and
  matched every saved points-to set for `ex`, Vim, and Python. Single-run
  solve times and the sentinel convention are recorded in
  [published program inputs](published-program-inputs.md).
- [x] Added a separate exact-graph HIP solver with device-resident points-to
  sets and no quadratic dynamic-edge reservation. It matched all three
  archived answers. Three-run CPU/HIP medians show a 5.23× HIP win on Python,
  and HIP losses on Vim and `ex`, against the current untuned exact CPU
  solver; see [published program inputs](published-program-inputs.md).
- [x] Screened the other 12 complete archived graphs and validated four
  smaller held-out cases against the authors' saved answers. Three-run
  solve medians show HIP wins on Perl (9.54×) and SVN (3.82×), a loss on GCC,
  and near parity on `nh`. Six larger graphs exceed this HIP solver's dense
  two-matrix GPU storage budget; see [published program inputs](published-program-inputs.md).
- [x] First pinned held-out library-client measurements saved, including
  source hashes, CPU/HIP equality, and representation comparisons; see
  [held-out corpus](heldout-corpus.md).
- [x] Runtime and logical points-to storage tradeoffs analyzed for the frozen
  program; see [final evaluation](final-evaluation.md).
- [x] Negative results and limitations of the frozen evaluation reported.
- [x] Script reproduces the frozen evaluation table from raw campaign rows;
  see [final_evaluation.py](../benchmarks/final_evaluation.py).

## 15. Risks and fallback plans

| Risk | Mitigation |
| --- | --- |
| HIP unsupported on development GPU/OS | Verify on day one; arrange compatible GPU/cluster or focus on multicore CPU + GPU-capable remote host |
| GPU loses to optimized CPU | Study crossover regimes, batching, and memory behavior; report negative result rigorously |
| GPU dynamic graph updates too complex | Stage dynamic-edge discovery and propagation in synchronized epochs |
| Adaptive conversions are costly | Use hysteresis, epoch boundaries, and conversion budget; compare against fixed policies |
| Memory fragmentation or allocator contention | Preallocate arenas/pools and track allocation costs |
| SVF integration consumes schedule | Use stable constraint format and synthetic/hand-written real examples first; make adapter optional |
| Workload tuning overfits | Separate tuning and evaluation corpora |
| Limited novelty | Frame contribution as a measured joint-policy design; conduct focused related-work review before claiming novelty |

## 16. Final report structure

1. Motivation and research questions.
2. Background: Andersen analysis, dynamic constraint edges, GPU architecture.
3. Related work: GPU points-to analysis, hybrid sets, graph scheduling, CPU parallel solvers.
4. Semantics, input format, and correctness requirements.
5. Baseline implementations.
6. Adaptive representation design (B).
7. Adaptive scheduling design (D) and joint policy.
8. Experimental methodology and workloads.
9. Results: correctness, ablations, latency, throughput, memory, bottleneck breakdown.
10. Threats to validity, limitations, and future work.

## 17. Immediate next steps

1. The exact sequential CPU worklist now propagates bitset words and matches
   seven archived answers. In paired solve-only medians, active HIP beats it
   on Perl (4.40×), Python (2.74×), and SVN (3.28×), while CPU wins on the
   other four (see `docs/exact-cpu-baseline.md`). Full-output runs preserve
   HIP wins on Perl (2.34×), Python (1.90×), and SVN (2.33×); memory and
   wall-time details are in `docs/exact-end-to-end-memory.md`. Preserve the
   balanced result in the final report.
2. The exact HIP solver now has a one-matrix dirty-node mode, validated against
   seven archived answers and 1.29–3.42× faster than its original Jacobi mode
   in three-run solve-only medians (see `docs/exact-hip-active.md`). It still
   launches the full constraint task grid. Profile that mode before pursuing
   fact-level deltas or indirect-load scheduling; measure parse-plus-solve,
   peak memory, and the effect of field offsets and HCD separately. This exact
   solver is distinct from the adaptive `pta-v1` worklist.
3. `gdb` now matches the saved answer on CPU and HIP. `php` matches on HIP;
   its sequential solve exceeded five minutes. Single-run full-output gdb
   results and php HIP resource use are recorded in
   `docs/exact-end-to-end-memory.md`. Repeat the full eligible corpus against
   the strongest sequential CPU baseline, then report wins and losses. The
   project goal is met only if a parallel variant beats that baseline on a
   real input.
