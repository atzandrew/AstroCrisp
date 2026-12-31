#!/usr/bin/env bash
# Compiles the program gpu for link.py. In the container, after build_llvm.sh, build_mesa.sh and the build.sh of ../shader-check.
set -euo pipefail
OUT=/w/mac/gpu; mkdir -p "$OUT"
. /mac/flags.sh
sed 's/\*handles\[MESA_SHADER_STAGES\]/*handles[MESA_SHADER_MESH_STAGES]/' "$METAL/mali_gallium_pipeline.c" > "$OUT/mali_gallium_pipeline.c"
python3 /mac/say_why.py "$METAL" "$OUT"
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
for f in "$METAL"/mali_{gallium_{ctx,formats},imageblock,shader_cache}.c "$OUT"/mali_gallium_{pipeline,compute,queue,render,submit,worker}.c \
  "$METAL/mali_air_nir.c" /src/combine_threads.c /src/meet_at_barriers.c "$RT"/{air2nir,air_stitch,air_reflect,mfcs_zstd_stubs}.c "$METAL"/drm/malum_drm_{call,map}.c; do one "$f"; done
for p in "${pids[@]}"; do wait "$p"; done; pids=()
(FLAGS+=(-Dmalum_drm_clear_loss=panthor_clear_loss); mac-cc "${FLAGS[@]}" -c "$METAL/drm/malum_drm_sync.c" -o "$OUT/malum_drm_sync.o") & pids+=($!); O+=("$OUT/malum_drm_sync.o") # panfrost_calls.c wraps it
one /mac/panfrost_calls.c; one /ac/gpu/macos/gpu.c
mac-cc -c "$OUT/air.s" -o "$OUT/air.o" & pids+=($!); O+=("$OUT/air.o")
mac-c++ -std=c++17 -O2 -fno-rtti -fno-exceptions -DNDEBUG -I/w/mac/llvm-src/llvm/include -I/w/mac/llvm-build/include -c "$RT/air2nir_passes.cpp" -o "$OUT/passes.o" & pids+=($!); O+=("$OUT/passes.o")
for p in "${pids[@]}"; do wait "$p"; done
printf '%s\n' "${O[@]}" > "$OUT/objects"
echo compiled
