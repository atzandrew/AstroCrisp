#!/bin/bash
# SPDX-License-Identifier: MIT
# On the phone, as root: many programs on the GPU at once, programs that are killed, and everything together. In the end the driver has to hold exactly what it held before.
#   stress.sh FOLDER BUNDLE [SECONDS] [KILLS] [LONG]     FOLDER has metal_test and g57/n with the native tests
# Each metal_test decides by itself what is right. Under this load only its time limits are longer (SLOW)
cd "$1" || exit 2
B=$2 S=${3:-60} KILLS=${4:-100} LONG=${5:-300} OUT=$1/stress; rm -rf "$OUT"; mkdir -p "$OUT"; export SLOW=8
count() { g57/n/kernel_test =counters -; }
rounds() { # NAME END TEST...: the same tests again until END
  local name=$1 end=$2; shift 2
  while [ "$(date +%s)" -lt "$end" ]; do ./metal_test --bundle "$B" "$@"; done > "$OUT/$name" 2>&1
}
natives() { # END
  while [ "$(date +%s)" -lt "$1" ]; do for t in copies recorder "draw run" "states run" "textures run"; do (cd g57/n; ./native_$t) || echo "WRONG native_$t: $?"; done; done > "$OUT/native" 2>&1
}
SETS=("compute constants order" "arguments formats" "textures blocks" "stage_input draw" "depth samples shapes" "blend sampling" "targets fragment_arguments" "handlers threads parallel" "hazards queues" "heaps residency blits" "surfaces no_copy files" "passes tiles")
before=$(count | head -1); echo "before: $before"; count | tail -1

echo "== ${#SETS[@]} programs, $S s"; end=$(($(date +%s) + S))
for i in "${!SETS[@]}"; do rounds "many.$i" $end ${SETS[$i]} & done; wait

echo "== $KILLS programs killed at work while another works"; touch "$OUT/kills"; tries=0 k=0; T=(draw compute passes hazards textures)
(while [ -e "$OUT/kills" ]; do ./metal_test --bundle "$B" compute draw; done > "$OUT/beside" 2>&1) &
while [ $k -lt "$KILLS" ] && [ $tries -lt $((KILLS * 10)) ]; do
  ./metal_test --bundle "$B" --one ${T[$((tries % 5))]} 0 > /dev/null 2>&1 & p=$!
  sleep 0.$((RANDOM % 2))$((RANDOM % 10)); kill -9 $p 2> /dev/null; wait $p 2> /dev/null; [ $? = 137 ] && k=$((k + 1)); tries=$((tries + 1)) # 137: it was the signal that ended it
done; rm "$OUT/kills"; wait; echo "$k killed in $tries tries"; [ $k = "$KILLS" ] || echo "WRONG too few killed" > "$OUT/kill"
count | tail -1

echo "== everything at once, $LONG s"; end=$(($(date +%s) + LONG))
natives $end & for i in 0 1 2; do rounds "all.$i" $end & done; wait

right=$(cat "$OUT"/* | grep -cE '^ *ok  '); wrong=$(cat "$OUT"/* | grep -cE '^OFF|WRONG'); echo "$right right, $wrong wrong"; grep -hE '^OFF|WRONG' "$OUT"/* | sort | uniq -c | sort -rn | head -20
for ((i = 0; i < 50; i++)); do after=$(count | head -1); [ "$after" = "$before" ] && break; sleep .1; done
echo "after:  $after"; count | tail -1
[ "$after" = "$before" ] && [ "$wrong" = 0 ]
