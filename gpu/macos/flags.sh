# For bash, in the container after build_mesa.sh: FLAGS for code that uses Mesa
. /w/mac/env.sh
METAL=/w/shader-check/mali-g610/metal # a copy with our changes: ../shader-check/build.sh
RT=/w/shader-check/malum/drivers/v3d71/air2v3d/runtime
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
