#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# All tests of the new graphics driver that run on this computer, one after the other, and one table at the end.
#   OUT=build/step4/NAME gpu/plugin/test/everything.sh [-l] [NAME ...]
# NAME: only these, by the first column; 'tests', 'mac' or 'plants' for one kind. -l: lists them. LOCK: a file for flock, held while something heavy runs
# tests:  on Linux, over the stand-ins       mac: builds for macOS, and what runs there in QEMU, without the GPU       plants: does each test notice mistakes?
# Each one's output is in OUT/NAME.log. Nothing here needs or touches the phone. Ends well only if everything did.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../../.." && pwd); cd "$ROOT"; [ "${1:-}" != -l ] || OUT=build/list; OUT=$(realpath -m "${OUT:?}"); IN=/w/${OUT#"$ROOT"/build/}; T=gpu/plugin/test
case $OUT in "$ROOT"/build/*) ;; *) echo "OUT has to be in build/"; exit 2;; esac
LOCK=${LOCK:-$OUT/lock}; RT=$(realpath "$(clang -print-resource-dir)/lib"); PARTS_ALL="device commands resources encoders copies pipelines"; W=$OUT/native
export KERNEL=${KERNEL:-build/kext-step4/vma2_astro.img} # for QEMU, from kext/build.py
# The container of run_box.sh; 'nbox' with a /w of its own for gpu/native's build, whose folders have fixed names
IMAGE=(--security-opt label=disable --cap-add=SYS_PTRACE --cpus 2 -v /nix:/nix:ro -v "$ROOT/../ProjectMalum:/malum:ro" -v "$ROOT:/ac:ro" -v "$ROOT/gpu/macos:/mac:ro" -v "$ROOT/gpu/shader-check:/src:ro" -v "$RT:/usr/lib/clang/22/lib:ro")
box() { podman run --rm --init "${IMAGE[@]}" -v "$ROOT/build:/w" -w /w -e OUT="$1" "${@:2}"; }
nbox() {
  local lp # Mesa with llvmpipe, which runs compute shaders on the CPU. Without it copies_cpu says that it is missing
  mkdir -p "$W"/{mesa-src,mesa-build,pack}; for lp in build/mesa-lp build/tasks/mesa-lp; do [ ! -f $lp/src/gallium/drivers/llvmpipe/libllvmpipe.a ] || { mkdir -p "$W/mesa-lp"; set -- -v "$ROOT/$lp:/w/mesa-lp:ro" "$@"; break; }; done
  podman run --rm --init "${IMAGE[@]}" -v "$W:/w" -v "$ROOT/build/mesa-src:/w/mesa-src:ro" -v "$ROOT/build/mesa-build:/w/mesa-build:ro" -v "$ROOT/build/pack:/w/pack:ro" -v "$ROOT/gpu/native:/native:ro" \
    -v "$ROOT/gpu/shader-test:/st:ro" -v "$ROOT/gpu/job-check:/check:ro" -v "$ROOT/gpu/device-test:/dt:ro" -w /w "$@"
}

# ---- what there is: KIND NAME, and a function with that name ----
ALL=(
  "tests plugin"  "tests commands"  "tests panfrost"  "tests device"  "tests native"  "tests native_dry"  "tests copies_cpu"  "tests job_check"  "tests kernel"  "tests metal"  "tests replay"  "tests mesa_check"
  "mac bundle"  "mac metal_test"  "mac native_mac"  "mac bases"  "mac commands_bases"  "mac fake_bundle"  "mac device_bundle"  "mac pipelines_bundle"
  "plants own_plants"  "plants kernel_plants"  "plants commands_plants"  "plants device_plants"  "plants resources_plants"  "plants pipelines_plants"  "plants copies_cpu_plants"  "plants copies_blit_plants"  "plants encoders_plants"
)
# every *_test of every part, in all three forms. The tests of commands in plain C bring resources of their own, so they run without the other parts
plugin() { OUT=$OUT/plugin PARTS=$PARTS_ALL $T/build.sh -r access bases fake large open device copies encoders pipelines resources commands_metal; }
commands() { OUT=$OUT/commands PARTS=commands $T/build.sh -r commands; }
panfrost() { OUT=$OUT/panfrost PARTS="device commands" $T/build.sh -p -r access open; } # the same over kernel_panfrost.c, without a GPU; jobs only on the phone
device() { OUT=$OUT/device $T/device.sh; } # a folder of its own: it writes another build.ninja
copies_cpu() { native_there && nbox -e OUT=/w/copies astrocrisp-gpu bash /ac/$T/copies_cpu.sh; }
native_there() { [ -f "$W/native/libnative.a" ] || { echo "first: native"; return 1; }; }
native() { nbox astrocrisp-gpu bash -c 'bash /src/build.sh && bash /native/build.sh && bash /native/test/build.sh'; }
native_dry() { # every program without a GPU: the jobs are looked at, nothing is drawn
  native_there || return 1
  nbox -e NO_GPU=1 -e JOB_CHECK=2 astrocrisp-gpu bash -c 'bad=0; cd /w/native; mkdir -p run; for f in /ac/gpu/native/test/shaders/*.ll /dt/samples/*.ll; do llvm-as "$f" -o run/$(basename "$f" .ll).air || bad=1; done
    for p in fake/native_* fake_g57/kernel_test; do
      with=run; export STEP=1
      case $p in
      *native_cases|*native_windows) continue;; # these two need data from the phone
      *native_groups) STEP=32;;                 # the memory there is never used again: not every size of a group
      *kernel_test) with=; export SECONDS=3; unset NO_GPU;;      # the last one: there something does run, in our stand-in for the GPU
      esac
      r=0; log=$(basename $p).log; timeout 300 ./$p $with > $log 2>&1 || r=$?; grep -qE "  WRONG  |^0 of 0" $log && r=1
      [ $r = 0 ] && echo "ok   $p: $(tail -n 1 $log | cut -c1-120)" || { bad=1; echo "FAIL $p ($r): $(grep -m1 -aE "WRONG|FAIL" $log | cut -c1-180)"; }
    done; exit $bad'
}
job_check() { mkdir -p "$OUT/job-check"; podman run --rm --init "${IMAGE[@]}" -v "$ROOT/build:/w:ro" -v "$OUT/job-check:/w/job-check" -v "$ROOT/gpu/job-check:/check:ro" -w /w/job-check astrocrisp-gpu bash /check/test.sh; }
kernel() { OUT=$OUT/kernel kext/g57/test/test.sh -j 2; }
metal() { OUT=$OUT/metal gpu/metal-test/check.sh; }
replay() { # private recordings, if there are any: does everything compile, and are the jobs in order?
  native_there || return 1
  ls build/live/rec/*.rec > /dev/null 2>&1 || { echo "no recordings here"; return 0; }
  nbox -e NO_GPU=1 -v "$ROOT/build/live/rec:/rec:ro" astrocrisp-gpu bash -c '/w/native/fake/old_to_native /rec/*.rec'
}
mesa_check() { native_there && nbox astrocrisp-gpu bash /native/mesa/check.sh /w/mesa-src /w/mesa-build /w/mesa-check /w/native; } # Mesa has to have the patches of gpu/native/mesa
bundle() { OUT=$OUT/bundle gpu/plugin/build.sh; }
# The whole bundle with the stand-in for the kernel inside, and its tests on macOS's own Metal in QEMU
fake_bundle() { OUT=$OUT/fake_bundle gpu/plugin/build.sh fake; }
fake_there() { [ -f "$OUT/fake_bundle/AstroG57Metal.bundle/Contents/MacOS/AstroG57Metal" ] || { echo "first: fake_bundle"; return 1; }; }
device_bundle() { fake_there && OUT=$OUT/fake_bundle $T/device_bundle.sh; }
pipelines_bundle() { fake_there && OUT=$OUT/fake_bundle $T/pipelines_bundle.sh; }
metal_test() { python3 -B gpu/metal-test/build.py "$OUT/metal_test"; }
native_mac() { # compiled and linked; they want the GPU
  native_there && nbox -v "$ROOT/build/mac:/w/mac:ro" -e OUT=/w/native_mac astrocrisp-gpu bash /ac/gpu/native/test/build_mac.sh && OUT=$W/native_mac python3 -B gpu/native/test/link_mac.py
}
bases() { [ -f "$OUT/plugin/plain/bases_test.log" ] || { echo "first: plugin"; return 1; }; OUT=$OUT/bases $T/bases.sh "$OUT/plugin/plain/bases_test.log"; }
commands_bases() { OUT=$OUT/commands_bases $T/commands_bases.sh; }
own_plants() { OUT=$OUT/plants $T/plants.py; }
kernel_plants() { OUT=$OUT/kernel kext/g57/test/plants.py -j 2; }
commands_plants() { OUT=$OUT/commands_plants $T/commands_plants.sh; }
device_plants() { OUT=$OUT/device $T/device.sh plants; }
resources_plants() { OUT=$OUT/plugin PARTS=$PARTS_ALL $T/build.sh resources || return 1; local r=0 f; for f in address thread; do box "$IN/plugin" -e FORM=$f astrocrisp-gpu bash /ac/$T/resources_plants.sh || r=1; done; return $r; }
pipelines_plants() { OUT=${OUT#"$ROOT"/}/pipelines_plants $T/pipelines_plants.sh; }
copies_cpu_plants() { native_there && nbox -e OUT=/w/copies astrocrisp-gpu bash /ac/$T/copies_cpu.sh plants; }
copies_blit_plants() { OUT=$OUT/plugin PARTS=$PARTS_ALL $T/build.sh copies || return 1; box "$IN/plugin" astrocrisp-gpu bash /ac/$T/copies_blit_plants.sh; }
encoders_plants() { [ -x $T/encoders_plants.sh ] || { echo "there is no $T/encoders_plants.sh"; return 1; }; OUT=$OUT/encoders_plants $T/encoders_plants.sh; }

if [ "${1:-}" = -l ]; then printf '%s\n' "${ALL[@]}"; exit; fi
mkdir -p "$OUT"; : > "$OUT/table"; bad=0; n=0
for x in "${ALL[@]}"; do
  read -r kind name <<< "$x"
  [ $# = 0 ] || [[ " $* " == *" $name "* || " $* " == *" $kind "* ]] || continue
  n=$((n + 1)); from=$SECONDS; r=0
  case $name in bases|commands_bases|device_bundle|pipelines_bundle|kernel) exec 9> "$LOCK"; flock 9;; esac # QEMU, and fuzzing
  ( exec 9>&-; "$name" ) > "$OUT/$name.log" 2>&1 || r=$?
  exec 9>&- || true
  last=$(grep -av '^[[:space:]]*$' "$OUT/$name.log" | tail -n 1 | cut -c1-130)
  printf '%-4s %-7s %-19s %5d s  %s\n' "$([ $r = 0 ] && echo ok || echo FAIL)" "$kind" "$name" $((SECONDS - from)) "$last" | tee -a "$OUT/table"
  [ $r = 0 ] || { bad=$((bad + 1)); grep -aE '^(FAIL|MISSED|BROKEN|GONE|NOT )|WRONG' "$OUT/$name.log" | head -n 8 | cut -c1-190 | sed 's/^/       /' | tee -a "$OUT/table"; }
done
echo "$((n - bad)) of $n ok; the table is $OUT/table"; [ $bad = 0 ] && [ $n -gt 0 ]
