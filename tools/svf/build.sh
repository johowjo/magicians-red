#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
revision=1a55605f1a4f1fffd0ea98c8999a93e304970f10
source_dir="$root/build/svf-source"
build_dir="$root/build/svf-upstream"
install_dir="$root/build/svf-install"

if [[ ! -d "$source_dir/.git" ]]; then
  git clone --depth 1 https://github.com/SVF-tools/SVF.git "$source_dir"
fi
if ! git -C "$source_dir" cat-file -e "$revision^{commit}" 2>/dev/null; then
  git -C "$source_dir" fetch --depth 1 origin "$revision"
fi
git -C "$source_dir" checkout --quiet --detach "$revision"

cmake -S "$source_dir" -B "$build_dir" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$install_dir" \
  -DLLVM_DIR="$(llvm-config --cmakedir)" \
  -DSVF_WARN_AS_ERROR=OFF
cmake --build "$build_dir"
cmake --install "$build_dir"
test_args=()
if [[ -x "$root/build/pta_ref" ]]; then
  test_args+=("-DPTA_REFERENCE=$root/build/pta_ref")
fi
if [[ -x "$root/build/pta_hip_solver" ]]; then
  test_args+=("-DPTA_HIP=$root/build/pta_hip_solver")
fi
cmake -S "$root/tools/svf" -B "$root/build/svf-export" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DSVF_DIR="$install_dir/lib64/cmake/SVF" \
  -DPTA_SVF_WPA="$install_dir/bin/wpa" \
  -DLLVM_DIR="$(llvm-config --cmakedir)" \
  "${test_args[@]}"
cmake --build "$root/build/svf-export"
if [[ -x "$root/build/pta_ref" ]]; then
  ctest --test-dir "$root/build/svf-export" --output-on-failure
fi
