#!/usr/bin/env bash
# Builds and runs test.c on this computer. In the container of ../shader-check, with the folders of ../device-test/build.sh
set -euo pipefail
M=/w/mesa-src; B=/w/mesa-build; OUT=/w/job-check; mkdir -p "$OUT"; INC=(-I/check)
for d in include src src/util src/compiler src/panfrost src/panfrost/genxml src/panfrost/lib src/gallium/include; do INC+=(-isystem "$M/$d" -isystem "$B/$d"); done
DEFS=$(python3 - "$B/compile_commands.json" <<'P'
import json, shlex, sys
c = next(e for e in json.load(open(sys.argv[1])) if e["file"].endswith("panfrost/pan_shader.c"))
print(" ".join(shlex.quote(a) for a in shlex.split(c["command"]) if a.startswith("-D")))
P
)
eval "DEFS=($DEFS)"
mapfile -t LIBS < <(cd "$B" && find "$PWD" -name 'libmesa_util*.a' -o -name 'libblake3.a' | sort)
clang -std=gnu11 -O1 -g -Wall -fsanitize=undefined -fsanitize-trap=undefined -D_GNU_SOURCE "${DEFS[@]}" "${INC[@]}" /check/job_check.c /check/test.c -o "$OUT/test" -Wl,--start-group "${LIBS[@]}" -Wl,--end-group -lm -lpthread -lz -lzstd
"$OUT/test"
