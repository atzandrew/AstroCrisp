#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# In the container, with this folder at /native/mesa: the patches' own tests on a patched tree. check.sh MESA-SOURCE MESA-BUILD WORK [NATIVE]
# NATIVE: what ../build.sh has made with that Mesa; then vertex-stores.patch, too. Of allocation.patch there is no test here: see what the compiler says to very large functions
set -euo pipefail
M=$1 B=$2 O=$3; mkdir -p "$O"; F=$M/src/panfrost/compiler/bifrost/bifrost_compile.c
sed -n '/^bi_emit_shift64(/,/^}/p' "$F" | sed '1s/^/static void /' > "$O/shift64.h"
clang -w -O1 -DSHIFT64="\"$O/shift64.h\"" "$(dirname "$0")/shift64_test.c" -o "$O/shift64"; "$O/shift64"
I=(); for d in include src src/panfrost src/panfrost/{lib,genxml,shared,compiler,model,util} src/gtest/include src/gtest src/compiler src/compiler/nir src/gallium/include; do I+=(-I"$M/$d" -I"$B/$d"); done
mapfile -t D < <(python3 -c 'import json, shlex, sys
c = next(e for e in json.load(open(sys.argv[1])) if e["file"].endswith("pan_earlyzs.c"))
print("\n".join(a for a in shlex.split(c["command"]) if a.startswith("-D")))' "$B/compile_commands.json")
clang -w -std=gnu11 "${D[@]}" "${I[@]}" -c "$M/src/panfrost/lib/pan_earlyzs.c" -o "$O/earlyzs.o"
clang++ -w -std=c++17 "${D[@]}" "${I[@]}" "$M"/src/panfrost/lib/tests/test-earlyzs.cpp "$M"/src/gtest/src/{gtest-all,gtest_main}.cc "$O/earlyzs.o" -lpthread -o "$O/earlyzs"
"$O/earlyzs" | tail -n 4
mapfile -t LIBS < <(find "$B" -name '*.a' ! -name '*clc*' ! -path '*/targets/*' | sort)
clang -w -std=gnu11 "${D[@]}" "${I[@]}" "$(dirname "$0")/bools_test.c" "$M/src/panfrost/compiler/pan_nir_lower_bool_to_bitsize.c" -Wl,--start-group "${LIBS[@]}" -Wl,--end-group -lz -lzstd -lexpat -lm -lpthread -ldrm -o "$O/bools"
"$O/bools"
for d in src/util/format src/panfrost/libpan src/panfrost/compiler/bifrost/valhall src/panfrost/compiler/bifrost; do I+=(-I"$M/$d" -I"$B/$d"); done
clang -w -std=gnu11 "${D[@]}" "${I[@]}" "$(dirname "$0")/memory_phis_test.c" -Wl,--start-group "${LIBS[@]}" -Wl,--end-group -lz -lzstd -lexpat -lm -lpthread -ldrm -o "$O/phis"
"$O/phis"
[ -n "${4:-}" ] || exit 0
OUT=$4 OLD=/w/shader-check; METAL=$OLD/mali-g610/metal
eval "$(sed -n '/^RT=/,/^eval/p' /native/build.sh | sed "s#M=/w/mesa-src; B=/w/mesa-build#M=$M B=$B#")"
clang -std=gnu11 -O1 -w "${DEFS[@]}" "${INC[@]}" -I/ac/gpu/plugin/test -c "$(dirname "$0")/stores_test.c" -o "$O/stores.o"
clang++ -o "$O/stores" "$O/stores.o" "$OUT"/{air2nir,air2nir_passes,mali_bindings,mali_compile,mali_imageblock,combine_threads,meet_at_barriers}.o "$OLD"/mali_air_nir.o \
  -Wl,--start-group "${LIBS[@]}" -Wl,--end-group $(llvm-config --libs --system-libs) -ldrm -lz -lzstd -lexpat -lm -lpthread
"$O/stores"
