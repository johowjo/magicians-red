# Strengthened sequential baseline for archived exact graphs

The exact CPU worklist now merges points-to bitset words across copy edges.
It builds a sparse word mask from each node's pending facts and propagates
that mask to copy destinations. When a load, store, or HCD constraint creates
a new edge, it initializes the destination by merging the source's full bitset.
The solver no longer keeps a second vector of every accumulated fact. Dynamic
edge discovery, field offsets, the HCD sentinel, and the worklist remain as
before. Output is serialized from the bitset in object order.

The optimized CPU solver matched the author's saved exact answer on all seven
tested archived graphs: ex, GCC, nh, Perl, Python, SVN, and Vim. Each checker
reported zero variables with extra or missing facts. The HIP solver had also
matched those same answers. Validation used `tools/svf/check_original_solution.py`
after writing each full solution.

## Paired CPU/HIP comparison

Three paired runs per graph on an AMD Ryzen 7 7700 and RX 9060 XT host, using the Nix dev
shell, Release builds, and the default active exact HIP solver. These are
medians of each solver's reported `solve_ms`; parsing and solution output are
excluded. Each run solves the whole graph from a fresh process. Raw samples,
timeouts, and graph hashes are in
`benchmarks/results/published-exact-optimized-*-gfx1200.json`.

| Graph | CPU ms | HIP ms | CPU / HIP | Faster |
| --- | ---: | ---: | ---: | --- |
| ex | 3.43 | 36.84 | 0.09× | CPU |
| GCC | 244.87 | 257.09 | 0.95× | CPU |
| nh | 313.32 | 322.08 | 0.97× | CPU |
| Perl | 2241.23 | 509.81 | 4.40× | HIP |
| Python | 13,312.20 | 4863.52 | 2.74× | HIP |
| SVN | 18,358.30 | 5590.54 | 3.28× | HIP |
| Vim | 5380.19 | 6228.52 | 0.86× | CPU |

These results support a concrete, bounded claim: the parallel exact solver is
faster than this strengthened sequential worklist on three real software
graphs, while the CPU wins on four. The previous sparse CPU baseline was much
slower on dense graphs; comparisons against it should not be used as the final
claim. The current CPU solver still has per-node worklist vectors and hash
sets for dynamic edges; a different sequential implementation or hardware
could change the relative result. The reported `solve_ms` excludes input
parsing and full solution serialization; the HIP measurement includes GPU
allocation and graph transfer after parsing. The parse-through-output wall
times and memory comparison are in `docs/exact-end-to-end-memory.md`.

To repeat one paired timing:

```sh
XDG_CACHE_HOME=/tmp/magicians-nix-cache nix develop --command \
  python3 benchmarks/original_exact_bench.py perl \
  build/published-original-graphs/perl-hcd-exact.txt \
  benchmarks/results/published-exact-optimized-perl-gfx1200.json
```
