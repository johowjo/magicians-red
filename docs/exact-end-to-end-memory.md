# End-to-end time and memory on archived exact graphs

The sequential CPU worklist and default active HIP solver were measured on
the seven archived graphs with saved exact answers. Both solvers had already
matched every saved answer. Each measurement starts a fresh process, reads the
prepared graph, and runs to a fixed point. A second run series also writes the
complete solution to a temporary file before the process exits. Graph
preparation from the author's compressed archives is outside these timings.

The host is an AMD Ryzen 7 7700 with a Radeon RX 9060 XT (gfx1200). Release
builds ran in the project's Nix dev shell. Each series has three paired
CPU/HIP runs per graph. Times below are medians; host RSS and GPU observed
memory delta are maxima across the three runs. Raw per-run data and graph
hashes are in `benchmarks/results/published-exact-wall-memory-gfx1200.json`
and `benchmarks/results/published-exact-full-output-gfx1200.json`.

## Wall time

| Graph | Parse + solve CPU / HIP (s) | Full output CPU / HIP (s) | Full CPU / HIP |
| --- | ---: | ---: | ---: |
| ex | 0.008 / 0.094 | 0.009 / 0.097 | 0.09× |
| GCC | 0.284 / 0.401 | 0.470 / 0.579 | 0.81× |
| nh | 0.359 / 0.472 | 0.509 / 0.620 | 0.82× |
| Perl | 2.546 / 0.577 | 3.407 / 1.453 | **2.34×** |
| Python | 14.010 / 5.040 | 19.357 / 10.170 | **1.90×** |
| SVN | 19.322 / 5.752 | 23.367 / 10.042 | **2.33×** |
| Vim | 5.772 / 8.173 | 7.082 / 9.395 | 0.75× |

HIP wins on Perl, Python, and SVN even when the complete answer is written.
Full output reduces the speedup because both solvers serialize the same large
fact sets, including a 1.47 GB Python answer and a 1.09 GB SVN answer. The
other four graphs favor CPU. The output files had identical byte counts for
CPU and HIP in every run; exact-answer correctness is established by the
separate saved-answer checks, not by file size.

## Memory

| Graph | CPU peak host RSS (MiB) | HIP peak host RSS (MiB) | HIP buffers on GPU (MiB) |
| --- | ---: | ---: | ---: |
| ex | 24 | 154 | 3 |
| GCC | 243 | 318 | 193 |
| nh | 282 | 347 | 223 |
| Perl | 486 | 155 | 30 |
| Python | 976 | 369 | 244 |
| SVN | 1189 | 438 | 314 |
| Vim | 5187 | 5198 | 5074 |

Host RSS is each child process's `wait4` maximum; the table uses the full
output run series. HIP buffer bytes sum the solver's explicitly allocated
points-to matrix, dirty flags, object sizes, rules, and change flag. HIP also
reports the drop in free GPU memory after upload and solve; that observed
delta includes runtime overhead and can fluctuate with GPU state. Its maximum
was 244 MiB on Perl, 458 MiB on Python, 464 MiB on SVN, and 5286 MiB on Vim
in the full-output series. Host RSS and GPU memory are different memory pools,
so the table reports them separately. Vim's dense row matrix makes it a
memory-intensive HIP case despite its modest number of final facts.

The full-output timing is the strongest measured claim for this implementation:
HIP improves exact analysis on three real software inputs against the
strengthened sequential baseline, with explicit losses elsewhere. The corpus
is still limited to seven validated graphs on one CPU/GPU host. Other CPU
implementations and hardware may change the result; the remaining fitting
archived graphs and field/HCD ablations should be evaluated before the final
report is frozen.

Reproduce the full-output series with:

```sh
XDG_CACHE_HOME=/tmp/magicians-nix-cache nix develop --command \
  python3 benchmarks/original_exact_end_to_end.py ex gcc nh perl python svn vim \
  --serialize-output --timeout 180 \
  --output benchmarks/results/published-exact-full-output-gfx1200.json
```
