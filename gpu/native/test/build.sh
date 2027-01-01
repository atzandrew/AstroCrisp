#!/usr/bin/env bash
# Builds build/native/run: the native driver's tests for Debian on the Astro, and build/native/fake: the same without a GPU, for the job
# check on this computer. In the same container as ../build.sh and after it, with ../shader-test at /st, ../job-check at /check and ../device-test at /dt.
set -euo pipefail
N=/ac/gpu/native # the whole checkout: some tests need their neighbours
OUT=${OUT:-/w/native}; OLD=/w/shader-check; M=/w/mesa-src; B=/w/mesa-build; mkdir -p "$OUT"/{o,run/lib,fake}
INC=(-I$N -I$N/test -I/st -I/check -I"$OUT/malum/drivers/v3d71/air2v3d/runtime" -I"$OLD/mali-g610/metal" -I/malum/drivers/v3d71/metal/v3d)
for d in include src src/compiler src/compiler/nir src/util src/panfrost src/panfrost/{compiler,model,shared,lib,genxml} src/gallium/include src/gallium/auxiliary; do
  INC+=(-isystem "$M/$d" -isystem "$B/$d"); done
INC+=(-isystem /usr/include/libdrm)
DEFS=$(python3 -c 'import json, shlex, sys
c = next(e for e in json.load(open(sys.argv[1])) if e["file"].endswith("panfrost/pan_shader.c"))
print(" ".join(shlex.quote(a) for a in shlex.split(c["command"]) if a.startswith("-D")))' $B/compile_commands.json)
eval "DEFS=($DEFS)"
P=()
cc_() { clang -std=gnu11 -O2 -g -Wall -Wno-shift-count-overflow -Wno-unused-function -Wno-unused-variable -Werror=implicit-function-declaration -D_GNU_SOURCE -DPAN_ARCH=9 -DNATIVE "${DEFS[@]}" "${INC[@]}" -c "$1" -o "$OUT/o/$(basename "$1" .c).o" & P+=($!); }
NATIVE=(); for f in $N/mali_*.c; do cc_ $f; NATIVE+=("$OUT/o/$(basename $f .c).o"); done
for f in $N/test/{panfrost,jobs,open_node,fake_panfrost}.c /check/{job_check,hook}.c; do cc_ $f; done
PROGRAMS=(); for f in $N/test/native_*.c /ac/gpu/replay/old_to_native.c; do cc_ $f; PROGRAMS+=("$(basename $f .c)"); done
for p in "${P[@]}"; do wait "$p"; done
mapfile -t LIBS < <(find $B -name '*.a' ! -name '*clc*' ! -path '*/targets/*' | sort)
# A library, so that a program only has what it calls
rm -f "$OUT/libnative.a"; ar rcs "$OUT/libnative.a" "${NATIVE[@]}" "$OUT"/{air2nir,air2nir_passes,mali_imageblock,combine_threads,meet_at_barriers}.o "$OLD/mali_air_nir.o"
LIBS+=("$OUT/libnative.a"); SHARED=("$OUT"/o/{panfrost,jobs,job_check,hook}.o)
link() { clang++ -Wl,--wrap=drmIoctl -o "$1" "${@:2}" "${SHARED[@]}" -Wl,--start-group "${LIBS[@]}" -Wl,--end-group $(llvm-config --libs --system-libs) -ldrm -lz -lzstd -lexpat -lm -lpthread; }
P=()
for p in "${PROGRAMS[@]}"; do
  link "$OUT/$p" "$OUT/o/$p.o" "$OUT/o/open_node.o" & P+=($!)
  link "$OUT/fake/$p" "$OUT/o/$p.o" "$OUT/o/fake_panfrost.o" & P+=($!)
done
for p in "${P[@]}"; do wait "$p"; done
# The same on our own kernel driver's interface, with fake_g57.cpp behind it, and the tests of that driver
INC+=(-I/ac/kext/g57 -I/ac/gpu/macos/include -I$N/test/fake_mach); mkdir -p "$OUT/fake_g57"; P=()
cc_ $N/test/g57_kernel.c; cc_ $N/test/kernel_test.c
clang++ -std=c++20 -O2 -g -Wall -I/ac/kext/g57 -I/ac/gpu/macos/include -I$N/test/fake_mach -I$N/test -c $N/test/fake_g57.cpp -o "$OUT/o/fake_g57.o" & P+=($!)
for p in "${P[@]}"; do wait "$p"; done
SHARED=("${SHARED[@]/*\/panfrost.o/$OUT/o/g57_kernel.o}"); SHARED=("${SHARED[@]/*\/hook.o/$OUT/o/fake_g57.o}"); P=()
for p in "${PROGRAMS[@]}"; do clang++ -o "$OUT/fake_g57/$p" "$OUT/o/$p.o" "${SHARED[@]}" -Wl,--start-group "${LIBS[@]}" -Wl,--end-group $(llvm-config --libs --system-libs) -ldrm -lz -lzstd -lexpat -lm -lpthread & P+=($!); done
clang++ -o "$OUT/fake_g57/kernel_test" "$OUT"/o/{kernel_test,fake_g57}.o -lpthread & P+=($!)
for p in "${P[@]}"; do wait "$p"; done
# Debian on the Astro has an older C library, so the programs bring their own
ldd "$OUT/${PROGRAMS[0]}" | grep -oE '/[^ ]+' | xargs -I{} cp -L {} "$OUT/run/lib/"
for p in "${PROGRAMS[@]}"; do strip -o "$OUT/run/$p" "$OUT/$p"; done
printf '#!/bin/sh\ncd "$(dirname "$0")"\np=$1; shift\nexec ./lib/ld-linux-aarch64.so.1 --library-path ./lib ./$p "$@"\n' > "$OUT/run/run.sh"; chmod +x "$OUT/run/run.sh"
for f in $N/test/shaders/*.ll /dt/samples/*.ll; do llvm-as "$f" -o "$OUT/run/$(basename "$f" .ll).air"; done
echo "built ${PROGRAMS[*]}"
