#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Compiles the native driver's tests for macOS, for link_mac.py. In the container of ../../macos/run_box.sh, after its setup.sh, build_llvm.sh and build_mesa.sh:
#   gpu/macos/run_box.sh bash /ac/gpu/native/test/build_mac.sh && python3 gpu/native/test/link_mac.py
# The newest ../../shader-check has to be built, and mac/mesa-src to be from the same Mesa as mesa-src, or the two compile differently.
set -euo pipefail
N=/ac/gpu/native; OUT=${OUT:-/w/native/mac}; mkdir -p "$OUT/o"
. /mac/flags.sh
mkdir -p "$OUT/zig"; export ZIG_GLOBAL_CACHE_DIR=$OUT/zig ZIG_LOCAL_CACHE_DIR=$OUT/zig # not that of build/mac
rm -rf "$OUT/malum"; cp -r /w/shader-check/malum "$OUT/"
(cd "$OUT/malum" && GIT_CEILING_DIRECTORIES="$OUT" git apply -p0 $N/air2nir.patch)
cp "$METAL/mali_imageblock.c" "$OUT/"; patch -s -d "$OUT" -p0 < $N/imageblock.patch
NRT="$OUT/malum/drivers/v3d71/air2v3d/runtime"
pids=()
cc_() { mac-cc -I"$NRT" -I$N -I$N/test -I/ac/kext/g57 -I/ac/gpu/job-check -I/ac/gpu/shader-test "${FLAGS[@]}" -Werror=implicit-function-declaration -DPAN_ARCH=9 "${@:2}" -c "$1" -o "$OUT/o/$(basename "$1" .c).o" & pids+=($!); }
for f in "$NRT/air2nir.c" "$OUT/mali_imageblock.c" $N/mali_*.c "$METAL/mali_air_nir.c" /src/{combine_threads,meet_at_barriers}.c; do cc_ "$f" -DNATIVE; done
for f in $N/test/{jobs,g57_kernel}.c $N/test/native_*.c /ac/gpu/job-check/job_check.c; do cc_ "$f"; done
mac-c++ -std=c++17 -O2 -fno-rtti -fno-exceptions -DNDEBUG -I/w/mac/llvm-src/llvm/include -I/w/mac/llvm-build/include -c "$NRT/air2nir_passes.cpp" -o "$OUT/o/air2nir_passes.o" & pids+=($!)
mac-cc -std=gnu11 -O2 -Wall -Wextra -Werror -I/mac/include -I/ac/kext/g57 -c $N/test/kernel_test.c -o "$OUT/o/kernel_test.o" & pids+=($!) # without Mesa
for p in "${pids[@]}"; do wait "$p"; done
echo compiled
