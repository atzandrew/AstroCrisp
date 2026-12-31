#!/bin/bash
# pack_recovery.sh [MACHINE]: Recovery with the GPU and the Metal plug-in, for the Astro (or qemu, which has no GPU).
# The plug-in is on the RAM disk's second partition. A job that stays behind when the shell ends puts it in place, but only when
# Recovery has mounted its data volume: just before that, its start script takes away every RAM disk.
cd "$(dirname "$0")/../.." || exit 1
E=/System/Library/Extensions
python3 boot/pack.py --machine ${1:-astro} --cores 0,4,5,6,7 --recovery --quiet --extra-args 'astro_gpu=1 astro_touch=1 bs_data_size=1024 fips_mode=0x40 launchd_log_serial=0' --program build/metal/MalumMaliMetal --feed-seconds 900 \
 --script "E=$E; C=\$E/MalumMaliMetal.bundle/Contents" \
 --script 'k() { echo "<key>$1</key><string>$2</string>"; }' \
 --script "l() { echo '<?xml version=\"1.0\" encoding=\"UTF-8\"?><plist version=\"1.0\"><dict>'; k CFBundleExecutable MalumMaliMetal; }" \
 --script 'm() { k CFBundleIdentifier com.malum.MalumMaliMetal; k CFBundleInfoDictionaryVersion 6.0; k CFBundleName MalumMaliMetal; }' \
 --script "n() { k CFBundlePackageType BNDL; k CFBundleVersion 27; k NSPrincipalClass MalumMaliMTLDevice; echo '</dict></plist>'; }" \
 --script 't() { echo "[PLUG] $SECONDS s: $*" >/dev/console; }' \
 --script 'i() { until mount | grep -q "tmpfs on .*Volumes.Data "; do sleep 1; done; t start; mount_tmpfs $E; t mount $?; mkdir -p $C/MacOS; dd if=/dev/disk0s2 of=$C/MacOS/MalumMaliMetal bs=64k; t copy $?; }' \
 --script 'j() { i; chmod 755 $C/MacOS/MalumMaliMetal; (l; m; n) >$C/Info.plist; t done $(ls $C); }' \
 --script "trap '' 1 15; set -m; j < /dev/null > /dev/null 2>&1 &" \
 --script 'exit'
