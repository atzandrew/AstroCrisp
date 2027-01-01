#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# All tests of kext/g57 on this computer: test.sh [-j N] [--plants] [NAME ...]
#   NAME_test.cpp   with AddressSanitizer and UndefinedBehaviorSanitizer. With THREADS in it, also as -DTHREADS with ThreadSanitizer
#   NAME_fuzz.cpp   with libFuzzer for 60 s, beginning with what is in fuzz_NAME/ beside it
#   --plants        and then plants.py, which takes longer than the rest
# At most 5 minutes without the plants. Output is in build/g57, or in OUT.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); OUT=${OUT:-$HERE/../../../build/g57}; mkdir -p "$OUT"; export OUT=$(cd "$OUT" && pwd); PLANTS_OUT=$OUT; OUT=$OUT/test; mkdir -p "$OUT"; OUT=$(cd "$OUT" && pwd)
JOBS=3; PLANTS=; NAMES=()
while [ $# -gt 0 ]; do case $1 in -j) JOBS=$2; shift;; --plants) PLANTS=1;; *) NAMES+=("$1");; esac; shift; done
FLAGS=(-std=c++20 -O1 -g -Wall -Wextra -Werror)
START=$SECONDS

one() { # kind, name
    local out=$OUT/$2.$1 log=$OUT/$2.$1.log from=$SECONDS flags=() src=$HERE/$2_test.cpp args=()
    case $1 in
    address) flags=(-fsanitize=address,undefined -fno-sanitize-recover=all);;
    thread) flags=(-DTHREADS -fsanitize=thread -Wno-unused-function);;
    fuzz) src=$HERE/$2_fuzz.cpp; flags=(-fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all); mkdir -p "$OUT/$2.found" "$OUT/$2.corpus"
        args=(-max_total_time=60 -timeout=10 -print_final_stats=1 -artifact_prefix="$OUT/$2.found/" "$OUT/$2.corpus"); [ -d "$HERE/fuzz_$2" ] && args+=("$HERE/fuzz_$2");;
    esac
    if ! clang++ "${FLAGS[@]}" "${flags[@]}" "$src" -o "$out" -lpthread > "$log" 2>&1; then
        echo "FAIL $2 ($1) does not compile, $log"; grep -m3 error: "$log"; return 1; fi
    if ! timeout 280 "$out" "${args[@]}" > "$log" 2>&1; then
        echo "FAIL $2 ($1) after $((SECONDS - from)) s, $log"; grep -m3 -E 'FAIL|ERROR:|WARNING: Thread|runtime error|again with' "$log" || tail -3 "$log"; return 1; fi
    echo "ok   $2 ($1), $((SECONDS - from)) s: $(tail -1 "$log")"
}

WORK=(); BAD=0; SKIPPED=0
[ ${#NAMES[@]} -gt 0 ] || NAMES=(hw space sched calls)
for n in "${NAMES[@]}"; do
    if [ -f "$HERE/$n"_test.cpp ]; then
        WORK+=("address $n"); grep -qw THREADS "$HERE/$n"_test.cpp && WORK+=("thread $n")
    else echo "skip $n: there is no test/${n}_test.cpp yet"; SKIPPED=$((SKIPPED + 1)); fi
    [ -f "$HERE/$n"_fuzz.cpp ] && WORK+=("fuzz $n")
done
for w in "${WORK[@]}"; do
    while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n || BAD=1; done
    one $w &
done
while [ "$(jobs -p | wc -l)" -gt 0 ]; do wait -n || BAD=1; jobs > /dev/null; done
echo "$((SECONDS - START)) s in all"; [ $((SECONDS - START)) -le 300 ] || { echo "FAIL more than 5 minutes"; BAD=1; }
if [ -n "$PLANTS" ]; then OUT=$PLANTS_OUT python3 "$HERE/plants.py" -j "$JOBS" || BAD=1; fi
[ $BAD = 0 ] && { [ $SKIPPED = 0 ] && echo "all ok" || echo "ok, but $SKIPPED skipped"; } || echo "NOT ok"; exit $BAD
