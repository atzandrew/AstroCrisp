#!/bin/sh
# SPDX-License-Identifier: MIT
# On the Astro's Debian, as root: install.sh FOLDER [test]. Puts macOS where the boot menu looks for it, with `test` for
# its entry "macOS test". FOLDER has macos.img (from boot/pack.py), stage2.sh,
# kexec_load.py, stop_dma.ko and keep_display.ko, and may have macos.disk (the RAM disk), keep_ufs.ko, KEEP_UFS and NO_WIFI (both empty files).
# The old files stay until all of the new ones are written, so there has to be room for both.
set -eu
from=$1
to=/var/lib/astrocrisp${2:+-$2}
case "${2:-}" in "" | test) ;; *) echo "only: test"; exit 1 ;; esac
for f in macos.img stage2.sh kexec_load.py stop_dma.ko keep_display.ko; do [ -f "$from/$f" ] || { echo "no $f in $from"; exit 1; }; done
rm -rf "$to.new"
mkdir -p "$to.new"
for f in macos.img macos.disk stage2.sh kexec_load.py stop_dma.ko keep_display.ko keep_ufs.ko KEEP_UFS NO_WIFI; do
    [ ! -f "$from/$f" ] || cp "$from/$f" "$to.new/$f"
done
(cd "$to.new" && sha256sum -- * > /run/astrocrisp.sums && mv /run/astrocrisp.sums SHA256SUMS)
sync
(cd "$to.new" && sha256sum --quiet -c SHA256SUMS)
rm -rf "$to"
mv "$to.new" "$to"
sync
echo "$to: $(du -sh "$to" | cut -f1)"
