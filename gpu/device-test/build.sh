#!/usr/bin/env bash
# Builds build/device-test/device_test: Malum's Mali render code for macOS, unchanged but for the GPU's version, on Linux's
# panfrost. Runs in the container of ../shader-check, after its build.sh, with the same folders and
#   /test   this folder (read-only)
#   /st     ../shader-test (read-only)
#   /metal  ../metal (read-only)
#   /replay ../replay (read-only): *_rec are the same tests with its recorder between them and the driver
#   /check  ../job-check (read-only): looks at every job before the GPU gets it
set -euo pipefail
SHARED=/w/shader-check; OUT=/w/device-test; mkdir -p "$OUT/o"
METAL=/w/shader-check/mali-g610/metal # a copy with our changes: ../shader-check/build.sh
RT="$SHARED/malum/drivers/v3d71/air2v3d/runtime"
M=/w/mesa-src; B=/w/mesa-build
INC=(-I/test/linux -I"$RT" -I"$METAL" -I"$METAL/.." -I/malum/drivers/v3d71/metal/v3d -I/malum/drivers/v3d71/metal/compositor -idirafter "$METAL/drm/include")
for d in include src src/compiler src/compiler/nir src/util src/panfrost src/panfrost/compiler src/panfrost/model src/panfrost/shared \
  src/panfrost/lib src/panfrost/lib/kmod src/panfrost/genxml src/gallium/include src/gallium/auxiliary src/gallium/drivers src/gallium/winsys \
  src/gallium/drivers/panfrost; do
  INC+=(-isystem "$M/$d" -isystem "$B/$d"); done
DEFS=$(python3 - "$B/compile_commands.json" <<'P'
import json, shlex, sys
c = next(e for e in json.load(open(sys.argv[1])) if e["file"].endswith("panfrost/pan_shader.c"))
print(" ".join(shlex.quote(a) for a in shlex.split(c["command"]) if a.startswith("-D")))
P
)
eval "DEFS=($DEFS)"
# Malum's own xf86drm.h only adds its calls; the real libdrm stays in front.
INC+=(-isystem /usr/include/libdrm)
FLAGS=(-std=gnu11 -O2 -g -w -D_GNU_SOURCE -include /test/linux/malum_calls.h -include /src/llvm_compat.h "${DEFS[@]}" "${INC[@]}")
# Mesa's check in panfrost_link_shader() reads a slot for every stage. Malum's table is shorter, as it builds without checks.
sed 's/\*handles\[MESA_SHADER_STAGES\]/*handles[MESA_SHADER_MESH_STAGES]/' "$METAL/mali_gallium_pipeline.c" > "$OUT/o/mali_gallium_pipeline.c"
grep -q 'handles\[MESA_SHADER_MESH_STAGES\]' "$OUT/o/mali_gallium_pipeline.c"
pids=(); objects=()
for f in "$METAL"/mali_{gallium_{compute,ctx,formats,queue,render,submit,worker},imageblock,shader_cache}.c "$OUT/o/mali_gallium_pipeline.c" "$METAL/mali_air_nir.c" /src/combine_threads.c /src/meet_at_barriers.c \
  "$RT"/{air2nir,air_stitch,air_reflect,mfcs_zstd_stubs}.c /test/panfrost_bo.c; do
  o="$OUT/o/$(basename "$f" .c).o"; objects+=("$o")
  clang "${FLAGS[@]}" -c "$f" -o "$o" & pids+=($!)
done
clang++ -std=c++17 -O2 -fno-rtti -fno-exceptions -DNDEBUG -c "$RT/air2nir_passes.cpp" -o "$OUT/o/passes.o" & pids+=($!)
for f in /test/device_test.c /test/samples_test.c /st/run_cases.c /st/shapes.c /st/edges.c /replay/replay.c /replay/record.c; do clang "${FLAGS[@]}" -I/test -c "$f" -o "$OUT/o/$(basename "$f" .c).o" & pids+=($!); done
clang "${FLAGS[@]}" -I/test -I/metal/pr107 -I"$METAL/drm" -DPRESENT="\"${PRESENT:-/metal/present.c}\"" -c /test/present_test.c -o "$OUT/o/present_test.o" & pids+=($!)
for f in /test/device_test.c /test/samples_test.c /st/run_cases.c; do clang "${FLAGS[@]}" -include /replay/record.h -I/test -c "$f" -o "$OUT/o/$(basename "$f" .c)_rec.o" & pids+=($!); done
for f in job_check hook; do clang "${FLAGS[@]}" -Wall -I/check -c /check/$f.c -o "$OUT/o/$f.o" & pids+=($!); objects+=("$OUT/o/$f.o"); done
for p in "${pids[@]}"; do wait "$p"; done
mapfile -t LIBS < <(cd "$B" && find . -name '*.a' ! -name '*clc*' ! -path '*/targets/*' | sort)
for program in device_test samples_test present_test run_cases shapes edges replay {device_test,samples_test,run_cases}_rec; do
  recorder=(); [[ $program != *_rec ]] || recorder=("$OUT/o/record.o")
  (cd "$B" && clang++ -Wl,--wrap=drmIoctl -o "$OUT/$program" "$OUT/o/$program.o" "${recorder[@]}" "${objects[@]}" "$OUT/o/passes.o" \
    -Wl,--start-group "${LIBS[@]}" -Wl,--end-group $(llvm-config --libs --system-libs) -ldrm -lz -lzstd -lexpat -lm -lpthread)
  echo "built $OUT/$program"
done
# Debian on the Astro has an older C library, so the programs bring their own.
RUN="${OUT:?}/run"; mkdir -p "$RUN/lib"
ldd "$OUT/device_test" | grep -oE '/[^ ]+' | xargs -I{} cp -L {} "$RUN/lib/"
for program in device_test samples_test present_test run_cases shapes edges replay {device_test,samples_test,run_cases}_rec; do strip -o "$RUN/$program" "$OUT/$program"; done
mkdir -p "$RUN/samples"; for f in /test/samples/*.ll /st/kernels/size.ll; do llvm-as "$f" -o "$RUN/samples/$(basename "$f" .ll).air"; done
printf '#!/bin/sh\ncd "$(dirname "$0")"\nexec ./lib/ld-linux-aarch64.so.1 --library-path ./lib ./${PROGRAM:-device_test} "$@"\n' > "$OUT/run/run.sh"
chmod +x "$OUT/run/run.sh"
