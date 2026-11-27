# Adaptive GPU Points-to Analysis

The first implementation is a deterministic CPU reference solver for the
versioned constraint format in [docs/semantics.md](docs/semantics.md).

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
build/pta_bench /tmp/sample.pta 7
```

`ctest` also runs a 400-case parser/solver differential and metamorphic suite,
including 100 cases with at least 64 objects.
Each case checks both the reference and dense-bitset worklist CPU solver with
the independent fixed-point verifier, compares their exact points-to sets and
induced edges, then confirms that reordering records and duplicating
constraints does not change the result. `pta_bench` prints median solver-only
and parse-plus-solve wall times in milliseconds. It warms and verifies each
solver before timing. The worklist solver is an optimized sequential baseline;
multicore and HIP baselines are still pending.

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

The CPU reference, semantic schema, and sequential dense-bitset worklist
baseline are implemented. The Linux development shell includes ROCm/HIP, and
the fixed dense HIP solver passes differential checks against the CPU reference
on the host GPU; see [docs/environment.md](docs/environment.md). Multicore CPU
and GPU performance baselines remain to be measured before adaptive policies.
