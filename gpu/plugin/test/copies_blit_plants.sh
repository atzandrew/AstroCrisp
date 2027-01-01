#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Does copies_blit_test notice mistakes in encoders/blit.m? Each line of copies_blit_plants.txt is one: NAME|what is there|what takes its place (\| is a |).
# After a build of copies_blit_test by build.sh with FORMS=address (a leak of what is no object shows only there) and all parts, in the same container (/ac, /w) with the same OUT. Writes to OUT/planted only.
set -euo pipefail
OUT=${OUT:?}; HERE=$(dirname "$0"); cd "$OUT"; mkdir -p planted; missed=0; n=0
THIS=address/o/gpu_plugin_encoders_blit.m.o
cc=$(ninja -t commands "$OUT/$THIS" | tail -n 1); ld=$(ninja -t commands "$OUT/address/copies_blit_test" | tail -n 1)
export ASAN_OPTIONS=detect_leaks=1 LSAN_OPTIONS=suppressions=/ac/gpu/plugin/test/lsan.supp:print_suppressions=0
try() { # the file as it is now in planted/blit.m
  sed -E 's|#include "\.\./|#include "/ac/gpu/plugin/|; s|#include "encoder.h"|#include "/ac/gpu/plugin/encoders/encoder.h"|' planted/blit.m > planted/now.m
  local c=${cc//\/ac\/gpu\/plugin\/encoders\/blit.m/$OUT/planted/now.m}; c=${c//$THIS/planted/blit.o}; eval "$c" 2> planted/cc.log || { cat planted/cc.log; exit 1; }
  local l=${ld//$THIS/planted/blit.o}; l=${l//address\/copies_blit_test /planted/test }; eval "$l"
  timeout 300 planted/test > planted/log 2>&1
}
cp /ac/gpu/plugin/encoders/blit.m planted/blit.m; try || { echo "it fails without a mistake"; tail -n 5 planted/log; exit 1; }
while IFS= read -r line; do
  [ -n "$line" ] || continue
  name=$(python3 - "$line" /ac/gpu/plugin/encoders/blit.m planted/blit.m <<'P'
import re, sys
name, old, new = (p.replace('\\|', '|') for p in re.split(r'(?<!\\)\|', sys.argv[1]))
text = open(sys.argv[2]).read()
assert text.count(old) == 1, f'not there once: {old}'
open(sys.argv[3], 'w').write(text.replace(old, new)); print(name)
P
)
  n=$((n + 1))
  if try; then echo "MISSED: $name"; missed=$((missed + 1)); else echo "found: $name ($(grep -m1 -aE 'FAIL|ERROR|ssert' planted/log | cut -c1-130))"; fi
done < "$HERE/copies_blit_plants.txt"
echo "$n planted mistakes, $missed missed"; [ $missed = 0 ]
