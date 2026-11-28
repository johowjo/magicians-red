# Guarded byte-operation exporter audit

This follow-up keeps the four candidates and source revisions from the
[frozen upstream executable audit](full-program-corpus.md). It changes only
the exporter's handling of `memset`, `llvm.memset`, and `memmove`, then reruns
the eligibility and exact-answer checks. It is **not** a timing experiment.
The complete new record is
[`full-program-eligibility-memops-gfx1200.json`](../benchmarks/results/full-program-eligibility-memops-gfx1200.json).

| Candidate | New result | First remaining blocker |
| --- | --- | --- |
| tiny-AES-C upstream test | Accepted; workload hash unchanged | — |
| heatshrink CLI | Rejected | `memset` of a pointer-bearing or unproven destination |
| heatshrink static tests | Rejected | `strcmp` external call |
| heatshrink dynamic tests | Rejected | `strcmp` external call |

The exporter accepts these byte writes only when the destination's LLVM
storage type contains no pointer fields. Such writes add no pointer-content
flow to `pta-v1`. It rejects pointer-bearing destinations because zeroing or
copying pointer storage requires semantics that this monotone constraint
format does not provide. Frontend fixtures exercise accepted byte buffers
and rejection of pointer-bearing `memset` and `memmove`; the exporter and
solver differential test passes.
As with the prior `memcpy` guard, an LLVM storage type is not a complete
provenance proof for arbitrary programs using opaque pointers and casts.
The libc byte functions are also rejected when their returned destination
pointer is used: this SVF path does not supply the required return-alias edge.

The CLI's `config cfg` is zeroed before its pointer fields are populated in
upstream source, but allowing it would require proving that ordering and
modeling the later external calls. The current type guard deliberately makes
no such claim. The test executables also reference `__ctype_b_loc`, formatted
I/O, and other C library functions after `strcmp`; clearing the first error
alone would not establish sound whole-program extraction. All three
heatshrink candidates share one source project, so they would not establish
performance generalization across independent software even if accepted.

The next corpus step should include independent programs whose pointer
behavior can be modeled and audited, rather than weakening the export guard
to obtain a timing case. A real-input parallel speedup remains unproven.
