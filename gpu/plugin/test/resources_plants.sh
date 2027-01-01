#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Do the tests of resources/ notice mistakes? Each line of resources_plants.txt is one: TEST|FILE under gpu/|NAME|what is there|what takes its place (\| is a |, \n a new line).
# After a build of the resources tests by build.sh, in the same container (/ac, /w) with the same OUT. FORM: address or thread. Writes to OUT/planted only.
# resources_plants.sh [PART OF A NAME]
set -euo pipefail
OUT=${OUT:?}; FORM=${FORM:-address}; HERE=$(dirname "$0"); cd "$OUT"; P=planted/$FORM; mkdir -p "$P"; missed=0; n=0
export ASAN_OPTIONS=detect_leaks=1:allocator_may_return_null=1 LSAN_OPTIONS=suppressions=/ac/gpu/plugin/test/lsan.supp:print_suppressions=0 TSAN_OPTIONS=suppressions=/ac/gpu/plugin/test/tsan.supp UBSAN_OPTIONS=halt_on_error=1
try() { # TEST FILE: with the file as it is now in planted
  local o=$FORM/o/gpu_$(echo "$2" | tr / _).o f=/ac/gpu/$2 c l
  sed -E "s|#include \"\.\./([a-z0-9_]+\.h)\"|#include \"$(dirname "$(dirname "$f")")/\1\"|; s|#include \"([a-z0-9_]+\.h)\"|#include \"\1\"|" "$P/now" > "$P/plant.${2##*.}"
  c=$(ninja -t commands "$OUT/$o" | tail -n 1); c=${c//"$f"/-I$(dirname "$f") $OUT/$P/plant.${2##*.}}; c=${c//"$OUT/$o"/$OUT/$P/plant.o}
  eval "$c" 2> "$P/cc.log" || { cat "$P/cc.log"; echo "it doesn't compile"; exit 1; }
  l=$(ninja -t commands "$OUT/$FORM/resources_$1_test" | tail -n 1); l=${l//"$OUT/$FORM/resources_$1_test "/$OUT/$P/test }
  case $l in *"$OUT/$o"*) l=${l//"$OUT/$o"/$OUT/$P/plant.o};; *) l=${l/-Wl,--start-group/$OUT/$P/plant.o -Wl,--start-group};; esac # before the library, whose own stays out
  eval "$l" 2> "$P/ld.log" || { tail -n 5 "$P/ld.log"; exit 1; }
  timeout "${LIMIT:-60}" "$P/test" > "$P/log" 2>&1 || { local r=$?; [ $r != 124 ] || echo "FAIL: no end" >> "$P/log"; return $r; }
}
for t in memory:plugin/resources/memory.c formats:native/mali_texture.c objects:plugin/resources/objects.c objects:plugin/resources/heaps.m; do
  [ -z "${1:-}" ] || break
  cp "/ac/gpu/${t#*:}" "$P/now"; try "${t%%:*}" "${t#*:}" || { echo "$t fails without a mistake"; tail -n 5 "$P/log"; exit 1; }
done
while IFS= read -r line; do
  case $line in *"${1:-}"*) ;; *) continue;; esac
  python3 - "$line" "$P" <<'E2'
import re, sys
test, file, name, old, new = (p.replace('\\|', '|').replace('\\n', '\n') for p in re.split(r'(?<!\\)\|', sys.argv[1]))
text = open('/ac/gpu/' + file).read()
assert text.count(old) == 1, f'{name}: there {text.count(old)} times: {old}'
open(sys.argv[2] + '/now', 'w').write(text.replace(old, new)); open(sys.argv[2] + '/what', 'w').write(f'{test}\n{file}\n{name}\n')
E2
  { read -r test; read -r file; read -r name; } < "$P/what"; n=$((n + 1))
  if try "$test" "$file"; then echo "MISSED: $name"; missed=$((missed + 1)); else echo "found: $name ($(grep -m1 -aE 'FAIL|ERROR:|WARNING: Thread|runtime error' "$P/log" | cut -c1-140))"; fi
done < "$HERE/resources_plants.txt"
echo "$n planted mistakes, $missed missed"; [ $missed = 0 ]
