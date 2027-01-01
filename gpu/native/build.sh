#!/usr/bin/env bash
# Builds build/native/g57_shader_check: ../shader-check's program with the native driver's compiler. In the same container, after
# ../shader-check/build.sh, with this folder at /native.
set -euo pipefail
OUT=${OUT:-/w/native}; OLD=/w/shader-check; mkdir -p "$OUT"
rm -rf "$OUT/malum"; cp -r "$OLD/malum" "$OUT/"; METAL=$OLD/mali-g610/metal
(cd "$OUT/malum" && GIT_CEILING_DIRECTORIES="$OUT" git apply -p0 /native/air2nir.patch)
cp "$METAL/mali_imageblock.c" "$OUT/"; patch -s -d "$OUT" -p0 < /native/imageblock.patch
RT="$OUT/malum/drivers/v3d71/air2v3d/runtime"; M=/w/mesa-src; B=/w/mesa-build
INC=(-I"$RT" -I/native -I"$METAL" -I/malum/drivers/v3d71/metal/v3d -I/malum/drivers/v3d71/metal/compositor)
for d in include src src/compiler src/compiler/nir src/util src/panfrost src/panfrost/{compiler,model,shared,lib,genxml} src/gallium/include src/gallium/auxiliary; do
  INC+=(-isystem "$M/$d" -isystem "$B/$d"); done
DEFS=$(python3 -c 'import json, shlex, sys
c = next(e for e in json.load(open(sys.argv[1])) if e["file"].endswith("panfrost/pan_shader.c"))
print(" ".join(shlex.quote(a) for a in shlex.split(c["command"]) if a.startswith("-D")))' $B/compile_commands.json)
eval "DEFS=($DEFS)"
cc_() { clang -std=gnu11 -O2 -g -w -Werror=implicit-function-declaration -DNATIVE "${DEFS[@]}" "${INC[@]}" "${@:3}" -c "$1" -o "$OUT/$2.o"; }
P=()
cc_ "$RT/air2nir.c" air2nir -include /src/llvm_compat.h & P+=($!)
cc_ "$OUT/mali_imageblock.c" mali_imageblock & P+=($!)
cc_ /native/mali_bindings.c mali_bindings & P+=($!)
cc_ /native/mali_compile.c mali_compile & P+=($!)
cc_ /native/mali_builtin.c mali_builtin & P+=($!)
cc_ /native/mali_service.c mali_service & P+=($!)
cc_ /native/mali_cache.c mali_cache & P+=($!)
cc_ /native/mali_guard.c mali_guard & P+=($!)
cc_ /src/g57_shader_check.c main & P+=($!)
cc_ /src/combine_threads.c combine_threads & P+=($!)
cc_ /src/meet_at_barriers.c meet_at_barriers & P+=($!)
clang++ -std=c++17 -O2 -fno-rtti -fno-exceptions -DNDEBUG -c "$RT/air2nir_passes.cpp" -o "$OUT/air2nir_passes.o" & P+=($!)
for p in "${P[@]}"; do wait "$p"; done
mapfile -t LIBS < <(find $B -name '*.a' ! -name '*clc*' ! -path '*/targets/*' | sort)
clang++ -o "$OUT/g57_shader_check" "$OUT"/{main,air2nir,air2nir_passes,mali_bindings,mali_compile,mali_imageblock,combine_threads,meet_at_barriers}.o "$OLD"/mali_air_nir.o \
  -Wl,--start-group "${LIBS[@]}" -Wl,--end-group $(llvm-config --libs --system-libs) -ldrm -lz -lzstd -lexpat -lm -lpthread
echo "built $OUT/g57_shader_check"
# cases_on_cpu, if there is a Mesa with llvmpipe (../shader-test/build_on_cpu.sh)
L=/w/mesa-lp; [ -d $L ] || exit 0
clang -std=gnu11 -O2 -g -w -Werror=implicit-function-declaration "${DEFS[@]}" "${INC[@]}" -I/st $(for d in src/gallium/drivers src/gallium/winsys/sw; do echo -isystem $M/$d; done) \
  -c /native/cases_on_cpu.c -o "$OUT/cases_on_cpu.o"
clang -std=gnu11 -O2 -g -w "${DEFS[@]}" "${INC[@]}" -c "$METAL/mali_gallium_formats.c" -o "$OUT/formats.o"
objcopy --weaken-symbol=mf_nir_options "$OLD/mali_air_nir.o" "$OUT/mali_air_nir_weak.o" # llvmpipe has its own
clang++ -rdynamic -o "$OUT/cases_on_cpu" "$OUT"/{cases_on_cpu,formats,mali_air_nir_weak,air2nir,air2nir_passes,mali_bindings,mali_compile,mali_imageblock,combine_threads,meet_at_barriers}.o \
  -Wl,--start-group $L/src/gallium/{winsys/sw/null/libws_null,drivers/llvmpipe/libllvmpipe}.a "${LIBS[@]}" -Wl,--end-group $(llvm-config --libs --system-libs) -ldrm -lz -lzstd -lexpat -lm -lpthread
echo "built $OUT/cases_on_cpu"
