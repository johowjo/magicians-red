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
`__assert_fail`. The exporter accepts the exact four-argument,
`noreturn` assertion-failure signature, which reads diagnostics and exits;
a source-level frontend fixture checks this path. The C source has no
explicit `memcpy`, but struct copies produce pointer-bearing LLVM `memcpy`
intrinsics. The exporter now runs SVF with `-field-limit=0` and accepts
full, constant-length copies of a directly identified typed aggregate. A
two-pointer-field fixture checks the expected field-insensitive union against
SVF Andersen on the same preprocessed bitcode; 16 active nodes agree, and
CPU and HIP outputs agree.

The exporter now traces loaded pointer slots through internal function
arguments and checks every direct callsite before accepting a full aggregate
copy. The `c_list_swap` callers all pass `CList` storage. A second fixture
checks this callsite proof against SVF Andersen; 23 active nodes agree.

The remaining `c_list_entry_offset` conversion subtracts a constant field
offset from a pointer converted to an integer. For this executable, the
offset is 8 bytes at every callsite, and every nonnull pointer loaded from
the local array comes from a `TestList.link` field at byte 8. The exporter
verifies that provenance and adds a base-object copy for the conversion.
A focused fixture checks the recovered source-level target and CPU/HIP
equality; an incorrect-offset fixture remains rejected. This is a guarded
field-insensitive case, not general integer-to-pointer support.

The complete pinned executable now exports as 1,502 nodes, 97 objects,
143 address, 293 copy, 205 load, and 134 store constraints. The benchmark
checks exact points-to sets and induced edges for every CPU and HIP variant
against the CPU reference before timing. SVF Andersen
on the preprocessed bitcode leaves the container-offset return empty, while
the guarded conversion points it to the `TestList` base object. Therefore
the full answer cannot be claimed as exact SVF equality at this cast.

One exploratory seven-repetition run on this machine, using
`build/pta_hip_bench build/full-program-corpus/c-list-test-basic.pta 7 4`,
measured solve-from-parsed medians of 0.544 ms for the sequential CPU
worklist, 0.906 ms for the one-thread CPU parallel solver, 1.854 ms for
HIP worklist, and 2.030 ms for HIP chunk-indexed worklist. HIP dense took
6.105 ms. This small real input does not show a parallel speedup over the
sequential worklist. These are exploratory timings, not the final benchmark
campaign.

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

The next research task is to identify a larger unmodified real input that
passes the exporter and has enough parallel pointer propagation to amortize
GPU setup. This c-list result establishes another real-input correctness
case but does not meet the real-input parallel speedup gate.
