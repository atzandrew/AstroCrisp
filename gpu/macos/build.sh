#!/usr/bin/env bash
# Compiles the program gpu for link.py. In the container, after build_llvm.sh, build_mesa.sh and the build.sh of ../shader-check.
set -euo pipefail
. /w/mac/env.sh
OUT=/w/mac/gpu; mkdir -p "$OUT"
METAL=/malum/drivers/experimental/mali-g610/metal; RT=/w/shader-check/malum/drivers/v3d71/air2v3d/runtime
M=/w/mac/mesa-src; B=/w/mac/mesa-build
INC=(-I/mac/include -I"$RT" -I"$METAL" -I"$METAL/.." -I"$METAL/drm" -I"$METAL/drm/include" -I/malum/drivers/v3d71/metal/v3d -I/malum/drivers/v3d71/metal/compositor)
for d in include src src/compiler src/compiler/nir src/util src/panfrost src/panfrost/compiler src/panfrost/model src/panfrost/shared \
  src/panfrost/lib src/panfrost/lib/kmod src/panfrost/genxml src/gallium/include src/gallium/auxiliary src/gallium/drivers src/gallium/winsys \
  src/gallium/drivers/panfrost; do
  INC+=(-isystem "$M/$d" -isystem "$B/$d"); done
DEFS=$(ninja -C $B -t commands src/gallium/drivers/panfrost/libpanfrost.a.p/pan_context.c.o | tail -n 1 | python3 -c '
import shlex, sys
print(" ".join(shlex.quote(a) for a in shlex.split(sys.stdin.read()) if a.startswith("-D")))')
eval "DEFS=($DEFS)"
FLAGS=(-std=gnu11 -O2 -w -include /src/llvm_compat.h -I/w/mac/llvm-src/llvm/include -I/w/mac/llvm-build/include "${DEFS[@]}" "${INC[@]}")
sed 's/\*handles\[MESA_SHADER_STAGES\]/*handles[MESA_SHADER_MESH_STAGES]/' "$METAL/mali_gallium_pipeline.c" > "$OUT/mali_gallium_pipeline.c"
# Apple's shader functions
python3 - "$OUT" /w/device-test/air <<'P'
import re, sys
from pathlib import Path
names = sorted(set(re.findall(r'"(\w+(?:Vertex|Fragment|Grayscale|Sover|Unpremultiply))"', Path("/test/device_test.c").read_text())))
asm = [".section __TEXT,__const"]
for i, n in enumerate(names):
    asm += [".p2align 4", f"_air_{i}:", f'.incbin "{sys.argv[2]}/{n}.air"', f"_air_{i}_end:", ".byte 0"]
asm += [".section __TEXT,__cstring"] + [f'_name_{i}: .asciz "{n}"' for i, n in enumerate(names)]
asm += [".section __DATA,__const", ".p2align 3", ".globl _embedded_air", "_embedded_air:"]
asm += [f".quad _name_{i}, _air_{i}, _air_{i}_end" for i in range(len(names))] + [".quad 0, 0, 0"]
Path(sys.argv[1], "air.s").write_text("\n".join(asm) + "\n")
P
pids=(); O=()
one() { local o="$OUT/$(basename "${1%.*}").o"; O+=("$o"); mac-cc "${FLAGS[@]}" -c "$1" -o "$o" & pids+=($!); }
for f in "$METAL"/mali_{gallium_{compute,ctx,formats,queue,render,submit,worker},imageblock,shader_cache}.c "$OUT/mali_gallium_pipeline.c" \
  /w/shader-check/mali_air_nir_v9.c "$RT"/{air2nir,air_stitch,air_reflect,mfcs_zstd_stubs}.c "$METAL"/drm/malum_drm_{call,map}.c; do one "$f"; done
for p in "${pids[@]}"; do wait "$p"; done; pids=()
(FLAGS+=(-Dmalum_drm_clear_loss=panthor_clear_loss); mac-cc "${FLAGS[@]}" -c "$METAL/drm/malum_drm_sync.c" -o "$OUT/malum_drm_sync.o") & pids+=($!); O+=("$OUT/malum_drm_sync.o") # panfrost_calls.c wraps it
one /mac/panfrost_calls.c; one /ac/gpu/macos/gpu.c
mac-cc -c "$OUT/air.s" -o "$OUT/air.o" & pids+=($!); O+=("$OUT/air.o")
mac-c++ -std=c++17 -O2 -fno-rtti -fno-exceptions -DNDEBUG -I/w/mac/llvm-src/llvm/include -I/w/mac/llvm-build/include -c "$RT/air2nir_passes.cpp" -o "$OUT/passes.o" & pids+=($!); O+=("$OUT/passes.o")
for p in "${pids[@]}"; do wait "$p"; done
printf '%s\n' "${O[@]}" > "$OUT/objects"
echo compiled
