# Adaptive GPU Points-to Analysis

This project compares exact CPU worklist and HIP points-to solvers on archived
program constraint graphs. The commands below reproduce the paper's reported
correctness, timing, and memory experiments.

## Reproducing the paper experiments

The paper uses the `andersengpu` authors' archived constraint graphs and
saved solutions, not synthetic `pta-v1` inputs. The reported machine had an
AMD Ryzen 7 7700 CPU and a Radeon RX 9060 XT with 16 GB of VRAM (`gfx1200`).
The pinned Nix shell provided GCC 16.2.0, ROCm 7.2.4, CMake, Ninja, and
Python. HIP measurements require x86-64 Linux, a supported AMD GPU, and access
to `/dev/kfd` and `/dev/dri`. The measured host also has an integrated AMD GPU.
If multiple GPUs are visible, set `ROCR_VISIBLE_DEVICES` to the discrete GPU's
index or UUID before timing; ROCm documents this Linux device-selection
variable [here](https://rocm.docs.amd.com/projects/HIP/en/latest/reference/env_variables.html).
Archive retrieval requires network access.

Run the following from the repository root inside the `nix develop` shell.
Substitute the HIP architecture reported by `rocminfo` if your GPU differs.
Check that CMake creates `build/pta_original_exact_hip`; a CPU-only build
cannot reproduce the HIP results. The archive fetcher checks ZIP CRCs and
writes SHA-256 hashes to `build/reproduction/graph-manifest.json`.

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

Full-answer runs create temporary files of about 2.85 GB for gdb and 7.45 GB
for php. Keep `TMPDIR` on a filesystem with enough free space. The prepared
graphs retain field offsets, object sizes, and HCD rules; the archive does not
identify the programs' exact source revisions.

The main comparison runs sequential CPU, 1/2/4/8-worker CPU, and HIP on the
same eight prepared graphs. `--validate` compares each mode's first complete
output with the archived answer. The JSON records three fresh-process samples
per mode, including end-to-end wall time, solve-only time, host peak RSS, and
HIP buffer bytes. Graph preparation and answer checking are outside the timed
process. The output is written under `build/reproduction/parallel.json`.
Inspect its validation messages, graph hashes, three-run medians, and peak RSS
values when comparing a new run with the paper.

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

The output records `median_solve_ms`, `validation`, and `gpu_buffer_bytes` for
each mode. The device-buffer figures are explicit solver allocations, not peak
device-wide memory.

The paper's capacity screen estimates dense-matrix requirements for six
additional archived graphs. It reads graph headers without solving the graphs;
it does not establish whether the final one-matrix HIP solver can run them.

```sh
python3 tools/svf/fetch_original_graphs.py build/published-original-graphs \
  --programs gimp gs linux mplayer pine tshark \
  --manifest build/reproduction/large-graph-manifest.json
python3 benchmarks/original_graph_screen.py \
  build/published-original-graphs/input \
  build/reproduction/capacity-screen.json
```

Inspect the six named programs' `two_dense_matrices_bytes` in
`build/reproduction/capacity-screen.json`. The screen also lists any previously
fetched graphs in the same input directory.

The supplemental php result is HIP-only because the sequential CPU solver
exceeded its five-minute timeout on the reported host. To check that boundary,
run the CPU mode separately with a 300-second timeout; the command is expected
to end with `TimeoutError` on that host and produces no completed JSON record.

```sh
python3 benchmarks/original_exact_end_to_end.py php \
  --modes cpu --serialize-output --repeats 1 --timeout 300 \
  --output build/reproduction/php-cpu-timeout.json
```

The HIP-only measurement is:

```sh
python3 benchmarks/original_exact_end_to_end.py php \
  --modes hip --serialize-output --validate --repeats 1 --timeout 600 \
  --output build/reproduction/php.json
```
