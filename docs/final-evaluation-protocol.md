# Frozen final evaluation protocol

This protocol was committed before timing the upstream tiny-AES-C executable.
The evaluated `pta-v1` file is the accepted case in the frozen
[full-program corpus](full-program-corpus.md), with expected SHA-256
`f5a1a291a2fe82f683c5de76c71adbed2619cbe82261b185acf3690bad98672e`.
Its upstream source revisions, compilation flags, and source/bitcode hashes
are fixed in `benchmarks/results/full-program-eligibility-gfx1200.json`.
No program is added or removed based on performance.

## Comparisons

The CPU reference and optimized worklist are measured, along with the
parallel solver at 1, 2, 4, and 8 threads. HIP variants are fixed dense
worklist and a 3 × 3 matrix: compact, cardinality-adaptive, and
occupancy-adaptive sets crossed with full-scan discovery, active-source
discovery, and active-source discovery plus propagation task buckets.
Task-bucket thresholds are frozen at 32/256 work units, with 32/64/256-thread
blocks. All variants must match the CPU worklist points-to sets and induced
edges. The CPU reference and worklist are also checked for a fixed point.

Primary outcome: median solve-from-parsed latency in milliseconds. Secondary
outcome: median parse-plus-solve latency from the `pta-v1` file. Compilation
and SVF export are outside both timing windows. Report all campaign medians,
their median and range; do not use the fastest campaign alone. Record HIP
conversion counts/bytes, sampled logical points-to storage and sampled device
memory. HIP memory readings come from a separate instrumented solve, which
synchronizes phases and is not a latency sample. Directory bytes describe
points-to directories, not total graph or scheduling storage.

Use three campaigns of nine timed solves per variant on the Radeon RX 9060 XT
(`gfx1200`) inside the pinned Nix development shell. Warm each variant before
timing. Rotate the HIP variant order across campaigns to reduce systematic
clock/thermal order effects. The CPU benchmark runs once per campaign. Save
raw campaign rows and exact workload hash in a committed JSON file. A failed
or mismatched run invalidates the campaign; record it rather than dropping a
slow variant. Do not change solver code, thresholds, or corpus membership in
response to the resulting timings.

The tiny-AES-C executable is one unmodified full program, not a representative
sample of software. Previously measured library clients informed GPU design
and are not independent held-out cases for this final scheduling comparison.
The report must state this limit and avoid a general real-world speedup claim.
