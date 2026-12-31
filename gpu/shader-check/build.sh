#!/usr/bin/env bash
# Builds build/shader-check/g57_shader_check. Runs in the container of ./Containerfile, with
#   /w      AstroCrisp's build folder: mesa-src (26.3.2 with Malum's Mali patches) and mesa-build
#   /malum  the ProjectMalum checkout (read-only)
#   /src    this folder (read-only)
set -euo pipefail
OUT=/w/shader-check; mkdir -p "$OUT"
# Malum's Mali changes to the translator go on a copy, as in its own tests.
rm -rf "$OUT/malum"; mkdir -p "$OUT/malum/drivers/v3d71/air2v3d"
cp -r /malum/drivers/v3d71/air2v3d/runtime "$OUT/malum/drivers/v3d71/air2v3d/"
rm -rf "$OUT/mali-g610"; cp -r /malum/drivers/experimental/mali-g610 "$OUT/"; METAL=$OUT/mali-g610/metal
GIT_CEILING_DIRECTORIES="$OUT" git -C "$METAL" apply /src/mali.patch # Valhall v9 and not v10; groups of threads that are too large for a G57
GIT_CEILING_DIRECTORIES="$OUT" git -C "$METAL" apply /src/cache.patch # a shader cache for WindowServer, too
GIT_CEILING_DIRECTORIES="$OUT" git -C "$METAL" apply /src/vertex-buffers.patch # the same vertex buffer twice
(cd "$OUT/malum" && GIT_CEILING_DIRECTORIES="$OUT" git apply "$METAL/air.patch" && GIT_CEILING_DIRECTORIES="$OUT" git apply /src/air2nir.patch) # and ours
RT="$OUT/malum/drivers/v3d71/air2v3d/runtime"
M=/w/mesa-src; B=/w/mesa-build
INC=(-I"$RT" -I"$METAL" -I/malum/drivers/v3d71/metal/v3d -I/malum/drivers/v3d71/metal/compositor)
for d in include src src/compiler src/compiler/nir src/util src/panfrost src/panfrost/compiler src/panfrost/model src/panfrost/shared src/gallium/include src/gallium/auxiliary; do
  INC+=(-isystem "$M/$d" -isystem "$B/$d"); done
# Mesa's own definitions: its structs depend on them.
DEFS=$(python3 - "$B/compile_commands.json" <<'P'
import json, shlex, sys
c = next(e for e in json.load(open(sys.argv[1])) if e["file"].endswith("panfrost/pan_shader.c"))
print(" ".join(shlex.quote(a) for a in shlex.split(c["command"]) if a.startswith("-D")))
P
)
eval "DEFS=($DEFS)"
cc_() { clang -std=gnu11 -O2 -g -w "${DEFS[@]}" "${INC[@]}" -c "$1" -o "$OUT/$2.o"; }
clang -std=gnu11 -O2 -g -w -include /src/llvm_compat.h "${DEFS[@]}" "${INC[@]}" -c "$RT/air2nir.c" -o "$OUT/air2nir.o" & p1=$!
cc_ "$METAL/mali_air_nir.c" mali_air_nir & p2=$!
cc_ /src/combine_threads.c combine_threads & p6=$!
cc_ /src/meet_at_barriers.c meet_at_barriers & p7=$!
cc_ "$METAL/mali_imageblock.c" mali_imageblock & p3=$!
clang++ -std=c++17 -O2 -fno-rtti -fno-exceptions -DNDEBUG -c "$RT/air2nir_passes.cpp" -o "$OUT/air2nir_passes.o" & p4=$!
cc_ /src/g57_shader_check.c main & p5=$!
for p in $p1 $p2 $p3 $p4 $p5 $p6 $p7; do wait "$p"; done
mapfile -t LIBS < <(cd "$B" && find . -name '*.a' ! -name '*clc*' ! -path '*/targets/*' | sort)
(cd "$B" && clang++ -o "$OUT/g57_shader_check" "$OUT"/{main,air2nir,air2nir_passes,mali_air_nir,mali_imageblock,combine_threads,meet_at_barriers}.o \
  -Wl,--start-group "${LIBS[@]}" -Wl,--end-group $(llvm-config --libs --system-libs) -ldrm -lz -lzstd -lexpat -lm -lpthread)
echo "built $OUT/g57_shader_check"
