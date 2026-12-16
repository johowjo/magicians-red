# Adaptive GPU Points-to Analysis

The first implementation is a deterministic CPU reference solver for the
versioned constraint format.

## Reproducing the paper experiments

The paper uses the `andersengpu` authors' archived constraint graphs and
saved solutions. These are different inputs from the synthetic `pta-v1`
examples below. The reported machine had an AMD Ryzen 7 7700 CPU and a
Radeon RX 9060 XT with 16 GB of VRAM (`gfx1200`). The pinned Nix shell
provided GCC 16.2.0, ROCm 7.2.4, CMake, Ninja, and Python. Reproducing HIP
measurements requires x86-64 Linux, a supported AMD GPU, and access to
`/dev/kfd` and `/dev/dri`. Archive retrieval requires network access.

Run the following from the repository root. Substitute the HIP architecture
reported by `rocminfo` if your GPU differs. The archive fetcher checks ZIP
CRCs and writes hashes to `build/reproduction/graph-manifest.json`.

```sh
nix develop
rocminfo
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_HIP_ARCHITECTURES=gfx1200
cmake --build build --target pta_original_exact \
  pta_original_exact_parallel pta_original_exact_hip -j2
mkdir -p build/reproduction/tmp
export TMPDIR="$PWD/build/reproduction/tmp"
python3 tools/svf/fetch_original_graphs.py build/published-original-graphs \
  --programs ex gcc nh perl python svn vim gdb php \
  --manifest build/reproduction/graph-manifest.json
for program in ex gcc nh perl python svn vim gdb php; do
  python3 tools/svf/prepare_original_exact.py \
    "build/published-original-graphs/input/${program}_nodes.txt.gz" \
    "build/published-original-graphs/input/${program}_constraints_after_hcd.txt.gz" \
    "build/published-original-graphs/${program}-hcd-exact.txt" \
    --hcd "build/published-original-graphs/input/${program}_hcd.txt.gz"
done
```

The main comparison runs sequential CPU, 1/2/4/8-worker CPU, and HIP on the
same eight prepared graphs. `--validate` compares each mode's first complete
output with the archived answer. The JSON records three fresh-process samples
per mode, including end-to-end wall time, solve-only time, host peak RSS, and
HIP buffer bytes. Graph preparation and answer checking are outside the timed
process. The output is written under `build/reproduction/` to preserve the
saved measurements.

```sh
python3 benchmarks/original_exact_end_to_end.py \
  ex gcc nh perl python svn vim gdb \
  --modes cpu parallel1 parallel2 parallel4 parallel8 hip \
  --serialize-output --validate --repeats 3 --timeout 600 \
  --output build/reproduction/parallel.json
```

The four-mode HIP ablation compares Jacobi and in-place updates, each with
and without dirty-node filtering. It validates the two additional modes and
records three solve-only samples per mode on seven graphs.

```sh
python3 benchmarks/original_exact_ablation.py \
  ex gcc nh perl python svn vim --repeats 3 --timeout 180 \
  --output build/reproduction/ablation.json
```

The supplemental php result is HIP-only because the sequential CPU solver
exceeded its five-minute timeout. Its complete answer is approximately
7.45 GB; the main comparison's gdb answer is approximately 2.85 GB. Put
`TMPDIR` on a filesystem with enough free space before running them.

```sh
python3 benchmarks/original_exact_end_to_end.py php \
  --modes hip --serialize-output --validate --repeats 1 --timeout 600 \
  --output build/reproduction/php.json
```

## Build and run

Enter the reproducible development shell first:

```sh
nix develop
```

Then, from that shell:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
build/pta_ref workload.pta
```

On x86_64 Linux, the same shell includes ROCm/HIP. To check the GPU compiler
and run a kernel on this host's `gfx1200` Radeon:

```sh
rocminfo
hipcc --offload-arch=gfx1200 tests/hip/smoke.cpp -o build/pta_hip_smoke
build/pta_hip_smoke
```

Use the architecture reported by `rocminfo` in place of `gfx1200` on another
GPU. Device execution requires access to `/dev/kfd` and `/dev/dri`.

Generate a seeded synthetic input with `pta_gen OUTPUT.pta SEED VARS OBJECTS [MAX_CONSTRAINTS_PER_KIND]`, then run it through the reference solver:

```sh
build/pta_gen /tmp/sample.pta 42 100 60 20
build/pta_ref /tmp/sample.pta
build/pta_bench /tmp/sample.pta 7 8
build/pta_hip_bench /tmp/sample.pta 7 8
build/pta_corpus /tmp/pta-corpus
build/pta_batch_hip 3 8 /tmp/pta-corpus/hub_*.pta
python3 benchmarks/generators/stress_corpus.py --variables 1024 --repetitions 5
```

`ctest` also runs a 400-case parser/solver differential and metamorphic suite,
including 100 cases with at least 64 objects.
Each case checks the reference, dense-bitset worklist, and sparse-delta
parallel CPU solvers with the independent fixed-point verifier, compares exact
points-to sets and induced edges, then confirms that reordering records and
duplicating constraints does not change the result. The parallel solver uses
`std::thread` workers with disjoint destination ranges per fixed-point round.
`pta_bench` reports median parse, solve-from-parsed, and parse-plus-solve wall
times in milliseconds for the reference, optimized sequential, and parallel
solvers. It verifies and warms each solver before timing. The third argument
caps the CPU thread count; the benchmark tests 1, 2, 4, and that cap, without
repeating duplicate counts. `pta_hip_bench` runs the same cases plus the fixed
dense HIP solver. Its second CSV table breaks HIP time into host setup,
allocation, upload, synchronized epochs, download, and result materialization.
The epoch wall time includes device-to-device copies, kernel launches, and the
per-epoch convergence transfer; it is not kernel-only time. The table also
reports epoch and kernel-launch counts. These phase times
do not include buffer destruction and can differ slightly from total solve time.

`pta_corpus` writes 24 deterministic graphs: random, long copy chain, copy
hub, and indirect load/store shapes, each at 64, 128, and 256 variable nodes
with two replicas. `pta_batch_bench REPETITIONS MAX_THREADS FILES...` measures
independent-graph throughput for a sequential worklist, a CPU worklist pool,
and the per-graph parallel CPU solver. `pta_batch_hip` adds two dense HIP
paths. Its `hip_host_loop` row launches a separate solve for each graph;
`hip_native_batch` packs graph data and shares kernel launches across graphs.
`hip_active_batch` removes individually converged graphs from later launches.
The single-graph `hip_worklist` variant propagates changed points-to words
from active source nodes and handles newly discovered indirect edges. Its
batch row, `hip_worklist_host_loop`, still solves one graph at a time.
Both tools report solve-from-parsed and parse-plus-solve graph rates.

To capture a compilation database with Bear, run configuration and compilation
inside the same Bear invocation. This lets Bear's macOS wrapper mode see which
compiler CMake selects:

```sh
mkdir -p build-bear
bear --output compile_commands.json -- bash -c \
  'cmake -S . -B build-bear -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build-bear --clean-first'
```

The flake pins nixpkgs in `flake.lock` and provides CMake, Ninja, Clang, and
`clang-format`. On macOS, the dev shell also supplies Nixpkgs' pinned Apple SDK;
CMake selects the Nix Clang wrapper and uses that SDK.

The solver prints one `pt VARIABLE OBJECT...` line per variable. An empty
points-to set prints only its variable ID. It validates its result with an
independent fixed-point check before printing.

On a system where CMake detects a HIP compiler, the build also creates
`pta_hip_solver` and runs `pta_hip_differential` under CTest. The HIP solver
uses dense points-to bitsets and a dense edge matrix, with synchronized epochs
for dynamic load/store edges and propagation. It is a correctness baseline;
its dense edge storage grows with the square of the variable count.

```sh
build/pta_hip_solver workload.pta
```

## Current status

The CPU reference, semantic schema, sequential dense-bitset worklist, and
multicore CPU baseline are implemented. The Linux development shell includes
ROCm/HIP, and the fixed dense HIP solver passes differential checks against
the CPU reference on the host GPU. The optional LLVM/SVF extractor and
source-level checks are also implemented. The HIP worklist has compact edge
storage, an active device queue, and a no-copy update path.
The native and active-graph HIP batch variants, a source-delta HIP worklist,
and a size-scaling profile are in place. Some synthetic single graphs favor
HIP, while the CPU worklist pool remains competitive on the tested batches.
