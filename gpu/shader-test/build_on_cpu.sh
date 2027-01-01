#!/usr/bin/env bash
# Builds build/st/on_cpu: run_cases with llvmpipe (on_cpu.c). In the container, after ../device-test/build.sh, with mesa-lp built from the
# same sources with -Dgallium-drivers=llvmpipe.
set -euo pipefail
O=/w/device-test/o; B=/w/mesa-lp; M=/w/mesa-src
INC=(-I/test); for d in include src src/compiler src/compiler/nir src/util src/gallium/include src/gallium/auxiliary src/gallium/drivers src/gallium/winsys/sw; do INC+=(-idirafter "$M/$d" -idirafter "$B/$d"); done
DEFS=$(python3 -c 'import json, shlex, sys
c = next(e for e in json.load(open(sys.argv[1])) if e["file"].endswith("panfrost/pan_shader.c"))
print(" ".join(shlex.quote(a) for a in shlex.split(c["command"]) if a.startswith("-D")))' /w/mesa-build/compile_commands.json)
eval "DEFS=($DEFS)"
clang -std=gnu11 -O2 -g -w -D_GNU_SOURCE "${DEFS[@]}" "${INC[@]}" -c /st/on_cpu.c -o "$O/../on_cpu.o"
objcopy --weaken-symbol=mf_nir_options $O/mali_air_nir.o # llvmpipe has its own
mapfile -t OBJECTS < <(ls $O/*.o | grep -vE '/(device_test|samples_test|present_test|run_cases|shapes|edges|replay|record|[a-z_]*_rec|hook|panfrost_bo|mali_air_nir_v9)\.o$')
ninja -C "$B" src/gallium/winsys/sw/null/libws_null.a src/gallium/drivers/llvmpipe/libllvmpipe.a > /dev/null
# All else is the same as in the GPU's build: also Panfrost's compiler options and lowering
mapfile -t LIBS < <(find /w/mesa-build -name '*.a' ! -name '*clc*' ! -path '*/targets/*' | sort)
for program in run_cases samples_test edges; do
clang++ -o /w/st/on_cpu.$program "$O/$program.o" "${OBJECTS[@]}" "$O/../on_cpu.o" -Wl,--start-group "$B"/src/gallium/{winsys/sw/null/libws_null,drivers/llvmpipe/libllvmpipe}.a \
  "${LIBS[@]}" -Wl,--end-group $(llvm-config --libs --system-libs) -ldrm -lz -lzstd -lexpat -lm -lpthread
done
ln -sf on_cpu.run_cases /w/st/on_cpu; echo built /w/st/on_cpu
