#!/bin/bash
# SPDX-License-Identifier: MIT
# bundle.sh LAYOUT-FOLDER DEBIAN-ROOTFS.img OUT.tar: what repartition.sh needs, with Debian's own e2fsprogs from an image of the Astro's Debian
set -euo pipefail
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
mkdir -p "$W/repart/bin" "$W/repart/lib"
cp "$1"/{layout,old-start,old-end,new-start,new-end} "$(dirname "$0")/repartition.sh" "$W/repart/"
get() { # a link is followed by hand, as debugfs does not
    local from=$1 to
    while to=$(/usr/sbin/debugfs -R "stat $from" "$2" 2>/dev/null | sed -n 's/^Fast link dest: "\(.*\)"/\1/p'); [ -n "$to" ]; do case $to in /*) from=$to ;; *) from=$(dirname "$from")/$to ;; esac; done
    /usr/sbin/debugfs -R "dump $from $3" "$2" 2>/dev/null; [ -s "$3" ] || { echo "no $1 in $2"; exit 1; }
}
for b in /usr/sbin/e2fsck /usr/sbin/resize2fs /usr/bin/dd; do get $b "$2" "$W/repart/bin/$(basename $b)"; done
needed() { readelf -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }
todo=$(for b in "$W"/repart/bin/*; do needed "$b"; done; echo ld-linux-aarch64.so.1)
while [ -n "$todo" ]; do
    next=
    for l in $todo; do
        [ -e "$W/repart/lib/$l" ] && continue
        get /usr/lib/aarch64-linux-gnu/$l "$2" "$W/repart/lib/$l"; next+=" $(needed "$W/repart/lib/$l")"
    done
    todo=${next# }; todo=$(echo $todo)
done
chmod 755 "$W"/repart/bin/* "$W"/repart/lib/* "$W/repart/repartition.sh"
tar -C "$W" --owner=0 --group=0 -cf "$3" repart
tar -tf "$3" | wc -l
