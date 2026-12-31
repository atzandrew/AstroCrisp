#!/usr/bin/env bash
# make_cases.sh OUT < LIST: in the container, turns a list for gen.py into OUT/*.case, with the reference's results in OUT/*.want
set -uo pipefail
OUT=$1; HERE=$(dirname "$0"); mkdir -p "$OUT"
[ -x "$OUT/../reference" ] && [ "$OUT/../reference" -nt "$HERE/reference.cpp" ] && [ "$OUT/../reference" -nt "$HERE/case.h" ] || clang++ -std=c++20 -O2 -g -w -rdynamic -mcpu=apple-m1 "$HERE/reference.cpp" -o "$OUT/../reference" || exit 2
python3 "$HERE/gen.py" "$OUT" || exit 2
one() {
  c=${1%.head}
  if [ -e "$c.vertex.ll" ]; then
    llvm-as -o "$c.vertex.air" "$c.vertex.ll" 2> "$c.err" || { echo "FAIL $c: vertex: $(head -2 "$c.err")"; exit; }
    { head -c -8 "$c.head"; python3 -c 'import struct, sys; d = open(sys.argv[1], "rb").read(); sys.stdout.buffer.write(struct.pack("<I", len(d)) + d + b"\0" * (-len(d) % 4))' "$c.vertex.air"; cat "$c.tail"; } > "$c.case"
  else cat "$c.head" "$c.tail" > "$c.case"; fi
  clang -w -O1 -mcpu=apple-m1 -shared -fPIC -o "$c.so" "$c.ll" 2> "$c.err" || { echo "FAIL $(basename "$c"): $(grep error "$c.err" | head -2)"; rm "$c.case"; exit; }
  timeout 60 "$OUT/../reference" "$c.case" "$c.so" "$c.want" 2> "$c.err" || { echo "FAIL $(basename "$c"): reference: $(head -1 "$c.err")"; rm "$c.case"; }
  [ -e "$c.vertex.ll" ] || timeout 60 "$OUT/../reference" "$c.case" "$c.so" "$c.other" backwards 2> /dev/null || rm -f "$c.other"
  [ -e "$c.vertex.ll" ] || timeout 60 "$OUT/../reference" "$c.case" "$c.so" "$c.shared" watch 2> /dev/null || rm -f "$c.shared"
  cmp -s "$c.want" "$c.shared" && rm -f "$c.shared"
  clang -w -O0 -mcpu=apple-m1 -shared -fPIC -o "$c.so0" "$c.ll" 2> /dev/null && timeout 60 "$OUT/../reference" "$c.case" "$c.so0" "$c.near0" 0 2> /dev/null || rm -f "$c.near0"
  rm -f "$c.so0"; for n in 1 -1; do timeout 60 "$OUT/../reference" "$c.case" "$c.so" "$c.near$n" "$(python3 -c "print($n / 512)")" 2> /dev/null || rm -f "$c.near$n"; done
  if cmp -s "$c.want" "$c.near1" && cmp -s "$c.want" "$c.near-1" && cmp -s "$c.want" "$c.near0"; then rm -f "$c.near1" "$c.near-1" "$c.near0"; fi
  rm -f "$c.head" "$c.tail" "$c.ll" "$c.so" "$c.vertex.ll" "$c.vertex.air"
}
export -f one; export OUT
ls "$OUT"/*.head | xargs -P 8 -I{} bash -c 'one {}'
