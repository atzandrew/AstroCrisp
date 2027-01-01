#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# everything.sh in less time: the same tests, in lanes that don't depend on each other, each with a folder of its own. What needs an earlier one's output stands behind it in the same lane.
#   OUT=build/step4/NAME gpu/plugin/test/lanes.sh [LANE ...]      for 8 cores and 16 GB: each lane uses about two cores
# QEMU takes the most memory, so all of that is in one lane. Ends well only if every test of everything.sh ran and was right.
set -uo pipefail
export LIMIT=${LIMIT:-900} # of a test, to find those that hang. Alone the slowest takes 150 s, but here they share the cores
ROOT=$(cd "$(dirname "$0")/../../.." && pwd); cd "$ROOT"; OUT=$(realpath -m "${OUT:?}"); T=gpu/plugin/test; mkdir -p "$OUT"
declare -A LANE=(
  [qemu]="plugin bases fake_bundle device_bundle pipelines_bundle commands_bases"
  [kernel]="kernel kernel_plants"
  [resources]="resources_plants"
  [native]="commands native native_dry native_mac copies_cpu mesa_check replay copies_cpu_plants copies_blit_plants bundle metal_test metal job_check device device_plants panfrost own_plants commands_plants"
  [programs]="pipelines_plants encoders_plants"
)
all=$($T/everything.sh -l | awk '{print $2}' | sort); [ "$all" = "$(tr ' ' '\n' <<< "${LANE[*]}" | sort)" ] || { echo "the lanes don't have exactly the tests of everything.sh"; exit 2; }
which=("$@"); [ $# -gt 0 ] || which=("${!LANE[@]}")
for l in "${which[@]}"; do [ -n "${LANE[$l]:-}" ] || { echo "no lane $l"; exit 2; }; done
bad=0; declare -A pid
for l in "${which[@]}"; do env -u LOCK OUT="$OUT/$l" $T/everything.sh ${LANE[$l]} > "$OUT/$l.log" 2>&1 & pid[$l]=$!; done
for l in "${which[@]}"; do wait "${pid[$l]}" || bad=1; done
for l in "${which[@]}"; do cat "$OUT/$l/table"; done | tee "$OUT/table"; echo "$(grep -c '^ok ' "$OUT/table") ok, $(grep -c '^FAIL' "$OUT/table") not, $((SECONDS / 60)) min"; exit $bad
