#!/usr/bin/env bash
# Builds and runs copies_cpu: the kernels of ../../native/mali_blit.c on this computer's CPU. In the container of ../../shader-check, with the whole checkout at
# /ac and Mesa at /w (mesa-src, mesa-build, mesa-lp), after ../../native/build.sh. OUT: where it goes.
# copies_cpu.sh [ROUNDS [SEED]], or copies_cpu.sh plants: every planted mistake has to be found
set -euo pipefail
OUT=${OUT:?}; M=/w/mesa-src; B=/w/mesa-build; L=/w/mesa-lp; N=/ac/gpu/native; mkdir -p "$OUT"
S=/w/shader-check; INC=(-I$N -I/w/native/malum/drivers/v3d71/air2v3d/runtime -I$S/mali-g610/metal -I/malum/drivers/v3d71/metal/v3d)
for d in include src src/compiler src/compiler/nir src/util src/panfrost src/panfrost/{compiler,model,shared,lib,genxml} src/gallium/include src/gallium/auxiliary src/gallium/drivers src/gallium/winsys/sw; do
  INC+=(-isystem $M/$d -isystem $B/$d); done
INC+=(-isystem /usr/include/libdrm)
DEFS=$(python3 -c 'import json, shlex, sys
c = next(e for e in json.load(open(sys.argv[1])) if e["file"].endswith("panfrost/pan_shader.c"))
print(" ".join(shlex.quote(a) for a in shlex.split(c["command"]) if a.startswith("-D")))' $B/compile_commands.json)
eval "DEFS=($DEFS)"
cc_() { clang -std=gnu11 -O1 -g -Wall -Wno-unused-function -Wno-unused-variable -Wno-shift-count-overflow -Werror=implicit-function-declaration -D_GNU_SOURCE -DPAN_ARCH=9 "${DEFS[@]}" "${INC[@]}" -c "$1" -o "$2"; }
mapfile -t LIBS < <(find $B -name '*.a' ! -name '*clc*' ! -path '*/targets/*' | sort)
link() { clang++ -o "$1" "$2" "$OUT"/{copies_cpu,mali_bindings,mali_texture,mali_jobs}.o -Wl,--start-group $L/src/gallium/{winsys/sw/null/libws_null,drivers/llvmpipe/libllvmpipe}.a "${LIBS[@]}" \
  -Wl,--end-group $(llvm-config --libs --system-libs) -ldrm -lz -lzstd -lexpat -lm -lpthread; }
cc_ /ac/gpu/plugin/test/copies_cpu.c "$OUT/copies_cpu.o" & cc_ $N/mali_blit.c "$OUT/mali_blit.o" & wait %1; wait %2
for f in mali_bindings mali_texture mali_jobs; do cc_ $N/$f.c "$OUT/$f.o"; done
link "$OUT/copies_cpu" "$OUT/mali_blit.o"
export LP_NUM_THREADS=${LP_NUM_THREADS:-2}
if [ "${1:-}" != plants ]; then exec "$OUT/copies_cpu" "$@"; fi
# NAME|what is there|what takes its place; \| is a | of the text
missed=0; n=0
while IFS='|' read name from to; do
  [ -n "$name" ] || continue
  python3 - "$N/mali_blit.c" "$OUT/plant.c" "$from" "$to" <<'P'
import sys
text = open(sys.argv[1]).read()
assert text.count(sys.argv[3]) == 1, f"not there once: {sys.argv[3]}"
open(sys.argv[2], "w").write(text.replace(sys.argv[3], sys.argv[4]))
P
  cc_ "$OUT/plant.c" "$OUT/plant.o"; link "$OUT/plant" "$OUT/plant.o"; n=$((n + 1))
  if timeout 300 "$OUT/plant" 6 > "$OUT/plant.log" 2>&1; then echo "MISSED: $name"; missed=$((missed + 1)); else echo "found: $name ($(grep -m1 -E 'WRONG|rror|ssert' "$OUT/plant.log" | cut -c1-110))"; fi
done < "$(dirname "$0")/copies_plants.txt"
echo "$n planted mistakes, $missed missed"; [ $missed = 0 ]
