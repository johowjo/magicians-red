# Independent C-list executable eligibility check

The unmodified upstream `test-basic.c` executable from
[`c-util/c-list`](https://github.com/c-util/c-list) was checked as an
exploratory candidate from a software project independent of tiny-AES-C and
heatshrink. Source revision:
`43616588184365651c623476337baeab61065e5c`.
The source SHA-256 is
`07fe7bd2108578e90b482a4142902a2ee2750a84eaa6b60c1a83971dca59ebef`;
the compiled bitcode SHA-256 is
`6ae2bf41c1fc2e04ac0d7dc44ca4993a840c4fe793c054a62ec91d86a05e023d`.
It is an upstream test with its own `main`, not a library unit or an authored
client.

The source compiles with the corpus `-O0`, value-name-preserving,
`-fno-builtin` LLVM bitcode flags. Its only undefined function is
`__assert_fail`. The exporter now accepts the exact four-argument,
`noreturn` assertion-failure signature, which reads diagnostics and exits;
a source-level frontend fixture checks this path. Export then rejects an
LLVM-generated `memcpy` into pointer-bearing or unproven storage. The C
source has no explicit `memcpy`; a struct copy produces this operation in
the bitcode. Ignoring it would lose pointer flow, so this candidate is not
eligible for solver timing.

Reproduce from the repository root inside `nix develop` after building the
SVF exporter. Clone the pinned checkout into `build/real-c-list` if it is
absent, then check out the stated revision:

```sh
git clone https://github.com/c-util/c-list.git build/real-c-list
git -C build/real-c-list checkout 43616588184365651c623476337baeab61065e5c
clang -O0 -Xclang -disable-O0-optnone -fno-discard-value-names \
  -fno-builtin -emit-llvm -c build/real-c-list/src/test-basic.c \
  -o build/full-program-corpus/c-list-test-basic.bc
build/svf-export/pta_svf_export \
  build/full-program-corpus/c-list-test-basic.bc \
  build/full-program-corpus/c-list-test-basic.pta
```

The next semantic implementation task is pointer-bearing aggregate copy
handling with an exact cross-check against SVF on focused fixtures. This
audit supplies no performance evidence and does not meet the real-input
parallel speedup gate.
