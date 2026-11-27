# Development environment check

Earlier check on a separate macOS development host (2026-11-27):

- macOS 26.3.1, Apple Silicon (`arm64`).
- CMake 4.1.2 executable available at `/opt/homebrew/bin/cmake`.
- AppleClang 15.0.0 C++ compiler selected by CMake.
- `hipcc` and `rocminfo` are not installed; no AMD ROCm/HIP target GPU is
  available on this host.

The CPU reference was developed and checked on that macOS host. HIP
compilation, device execution, and GPU measurements require a compatible ROCm
toolchain. The exact ROCm version, driver, GPU model, and wavefront width must
be recorded before implementing or tuning kernels.

Checked 2026-11-27 on the Linux host and in its development workspace:

- Linux kernel 7.2.9 (`x86_64`); no system C++ compiler or CMake on the
  default `PATH`.
- The host has two AMD GPUs bound to `amdgpu`: PCI IDs `1002:164e` and
  `1002:7590`. The latter reports 17,095,983,104 bytes of VRAM. The host
  exposes `/dev/kfd` and `/dev/dri/renderD128` and `renderD129`.
- The filesystem sandbox hides those device nodes. Hardware inspection above
  was performed outside the sandbox.
- `nix develop` resolves the pinned flake and supplies CMake 4.4.4, Ninja
  1.13.2, Clang 21.1.8, and GCC 16.2.0 (selected by CMake).
- The Linux development shell includes ROCm 7.2.4, `hipcc` (HIP
  7.2.53211-9999, ROCm Clang 22.0.0), and `rocminfo`. The latter reports a
  Radeon RX 9060 XT (`gfx1200`) and a Ryzen integrated GPU (`gfx1036`).
- `hipcc --offload-arch=gfx1200 tests/hip/smoke.cpp -o build/pta_hip_smoke`
  compiled successfully, and `build/pta_hip_smoke` passed on the host GPU.
  The dense HIP solver builds and its differential CTest target passes on the
  host GPU. All three CTest targets pass in the shell.
