# Dirty-node scheduling for archived exact graphs

The exact HIP solver now uses dirty-node scheduling by default. It keeps one dense
points-to matrix and marks a node dirty whenever an atomic merge adds a fact.
Copy and GEP constraints run only for dirty sources. Store constraints run
when the pointer or stored value changes; load and HCD constraints inspect
pointed-to objects and run when the pointer or relevant pointee changes.
Atomic reads make concurrent in-place propagation safe; every newly added fact
is reconsidered in the following epoch if an earlier read missed it.

This is **dirty-node scheduling**, not fact-level delta propagation: each epoch
still launches a task for every constraint and object word, and a dirty source
reprocesses its whole set. The original Jacobi mode remains available with `--jacobi` for
comparison. `--profile` synchronizes after each phase to diagnose costs and
must not be used for performance claims.

## Why this change

The original solver's phase profile on the RX 9060 XT (gfx1200) showed that
load processing dominated Perl (839 of 1116 ms), SVN (12,188 of 15,973 ms),
and Vim (7266 of 13,593 ms). Vim also spent 3577 ms copying the full matrix.
Raw diagnostic output is in
`benchmarks/results/published-exact-{perl,svn,vim}-phase-profile.txt`.

## Paired timings

Three paired, unprofiled solve-only runs per graph, in the Nix dev shell on
the same GPU. The table shows medians; raw samples and graph hashes are in
`benchmarks/results/published-exact-hip-modes-gfx1200.json`.

| Graph | Jacobi ms | Active ms | Jacobi / active |
| --- | ---: | ---: | ---: |
| ex | 46.3 | 35.9 | 1.29× |
| GCC | 597.6 | 257.8 | 2.32× |
| nh | 416.0 | 318.3 | 1.31× |
| Perl | 1007.6 | 459.6 | 2.19× |
| Python | 16,692.8 | 4875.6 | 3.42× |
| SVN | 15,883.8 | 5553.6 | 2.86× |
| Vim | 13,576.8 | 6020.4 | 2.26× |

Active mode matched the author's saved exact solution on all seven graphs:
zero variables with extra or missing facts. The checker compared 276,148,304
facts on Python and 217,859,777 on SVN. In-place scheduling reduced the
number of epochs on these graphs, but the exact count can vary with concurrent
execution order.

These numbers compare two HIP algorithms, not the final CPU/HIP research
claim. The exact sequential CPU solver is still untuned. The next evaluation
must optimize that CPU baseline, rerun exact-answer checks, and collect paired
CPU/active-HIP timings. Profile active mode again before choosing a further
GPU change; indirect load work and full task-grid launches remain candidates.

Reproduce the paired run with:

```sh
XDG_CACHE_HOME=/tmp/magicians-nix-cache nix develop --command \
  python3 benchmarks/original_exact_modes.py ex gcc nh perl python svn vim
```
