#!/bin/busybox sh
# SPDX-License-Identifier: MIT
# repartition.sh check | go | undo, in the rescue system (started with astro.noroot astro.ufsrw=1), from the folder that bundle.sh has made.
#   check  only reads: is this the disk that layout.py has seen, and does Debian fit?
#   go     makes Debian's file system smaller, then writes both partition tables
#   undo   writes the old tables back. Debian's file system stays small, which is harmless; what is in the new partitions is lost
# At every moment there is a whole table that fits the file system: it is small before its partition is, and the tables change one after the other,
# the second copy first, as the boot loader reads the first one. Each one is a single write.
cd "$(dirname "$0")" || exit 1
. ./layout
HERE=$PWD
say() { echo "repartition: $*"; echo "repartition: $*" > /dev/kmsg; }
stop() { say "STOPPED: $*"; exit 1; }
tool() { t=$1; shift; "$HERE/lib/ld-linux-aarch64.so.1" --library-path "$HERE/lib" "$HERE/bin/$t" "$@"; }
blocks() { tool dd if="$DISK" bs=4096 skip="$1" count="$2" iflag=direct status=none; } # from the storage, not from Linux's memory
sum() { sha256sum | cut -c1-64; }
start() { blocks 0 6 | sum; }
end() { blocks $((BLOCKS - 8)) 8 | sum; }
fs_blocks() { tool dd if="$DATA_DEV" bs=4096 count=1 iflag=direct status=none | od -An -tu4 -j1028 -N4 | tr -d ' '; } # s_blocks_count
write_end() { tool dd if="$1" of="$DISK" bs=32768 count=1 seek=$(((BLOCKS - 8) * 4096)) oflag=direct,seek_bytes conv=notrunc,fsync status=none; }
write_start() { tool dd if="$1" of="$DISK" bs=24576 count=1 oflag=direct conv=notrunc,fsync status=none; }

DISK=
for b in /sys/class/block/sd*; do
	grep -qx PARTNAME=userdata "$b/uevent" 2>/dev/null && { d=$(readlink -f "$b"); DISK=/dev/$(basename "${d%/*}"); DATA_DEV=/dev/${b##*/}; }
done
[ -n "$DISK" ] || stop "no partition named userdata"
[ "$DATA_DEV" = "$DISK$DATA" ] || stop "userdata is $DATA_DEV and not number $DATA"
[ "$(blockdev --getss $DISK)" = 4096 ] && [ "$(blockdev --getsize64 $DISK)" = $((BLOCKS * 4096)) ] || stop "another disk size"
grep -q "^$DISK" /proc/mounts && stop "something of the disk is mounted"
for f in old-start old-end new-start new-end; do
	want=$(grep "^$(echo $f | tr a-z- A-Z_)=" layout | cut -d= -f2)
	[ "$(sum < $f)" = "$want" ] || stop "$f is damaged"
done
s=$(start); e=$(end)
case "$s $e" in
"$OLD_START $OLD_END") state=old ;;
"$OLD_START $NEW_END") state=between ;;
"$NEW_START $NEW_END") state=new ;;
"$NEW_START $OLD_END") state=undoing ;;
*) stop "the partition tables are not those that layout.py has seen" ;;
esac
say "$1: $DISK, tables: $state, Debian's file system has $(fs_blocks) of $DATA_OLD blocks, and is to have $DATA_NEW"
for c in /sys/class/power_supply/*/capacity; do
	[ -r "$c" ] && n=$(cat "$c") && { [ "$n" -ge 40 ] || stop "the battery is at $n %"; }
done

fits() { # only reads
	smallest=$(tool resize2fs -P "$DATA_DEV" 2>/dev/null | sed -n 's/.*: *//p')
	[ -n "$smallest" ] || stop "resize2fs does not say how small Debian can be"
	say "Debian needs at least $smallest blocks"
	[ "$smallest" -le $((DATA_NEW - 262144)) ] || stop "that leaves less than 1 GiB free"
}
partitions() { # does Linux see what the layout says?
	blockdev --rereadpt $DISK || stop "Linux does not read the new table"
	sleep 2
	for want in "$DATA $DATA_FIRST $1" ${2:+"$MACOS $MACOS_FIRST $MACOS_BLOCKS" "$MACOS_SYSTEM $MACOS_SYSTEM_FIRST $MACOS_SYSTEM_BLOCKS" "$ASTROBOOT $ASTROBOOT_FIRST $ASTROBOOT_BLOCKS"}; do
		set -- $want
		p=/sys/class/block/${DISK#/dev/}$1
		[ "$(cat $p/start) $(cat $p/size)" = "$(($2 * 8)) $(($3 * 8))" ] || stop "partition $1 is not as planned"
	done
}

case "$1" in
check)
	[ $state = old ] && fits
	say "check: ok" ;;
go)
	[ $state = new ] && { say "go: it is done already"; exit 0; }
	[ $state = undoing ] && stop "an undo was cut off: undo first"
	for b in /sys/class/block/sd*; do # nothing but this disk and Debian's partition
		n=/dev/${b##*/}
		case $n in $DISK | $DATA_DEV) blockdev --setrw $n ;; *) blockdev --setro $n ;; esac
	done
	if [ "$(fs_blocks)" != $DATA_NEW ]; then
		tool e2fsck -f -p "$DATA_DEV"
		[ $? -le 1 ] || stop "Debian's file system has faults"
		fits
		say "making Debian's file system smaller; this may take minutes"
		tool resize2fs "$DATA_DEV" $DATA_NEW || stop "resize2fs failed"
		sync
	fi
	tool e2fsck -f -n "$DATA_DEV" || stop "Debian's file system is not whole; the tables are as before"
	[ "$(fs_blocks)" = $DATA_NEW ] || stop "the file system is not of the new size; the tables are as before"
	[ "$(start)" = $OLD_START ] || stop "the table has changed meanwhile"
	say "writing the second copy"
	write_end new-end || stop "it cannot be written"
	[ "$(end)" = $NEW_END ] || stop "it reads back wrong. The first copy is as before: undo"
	[ -e /repart-pause ] && { say "PAUSE"; sleep 60; } # for test.py: the worst moment for a power cut
	say "writing the first copy"
	write_start new-start || stop "it cannot be written: try undo"
	[ "$(start)" = $NEW_START ] || stop "IT READS BACK WRONG. Do not switch off: undo"
	partitions $DATA_NEW all
	for i in $MACOS $MACOS_SYSTEM $ASTROBOOT; do # nobody shall take the rest of Debian in there for a file system
		blockdev --setrw $DISK$i
		tool dd if=/dev/zero of=$DISK$i bs=1048576 count=4 oflag=direct conv=fsync status=none || stop "$DISK$i cannot be written"
	done
	tool e2fsck -f -n "$DATA_DEV" || stop "Debian's file system does not fit its partition"
	sync
	say "go: done" ;;
undo)
	[ $state = old ] && { say "undo: nothing to do"; exit 0; }
	blockdev --setrw $DISK
	write_end old-end && [ "$(end)" = $OLD_END ] || stop "the second copy cannot be written"
	write_start old-start && [ "$(start)" = $OLD_START ] || stop "THE FIRST COPY CANNOT BE WRITTEN. Do not switch off"
	partitions $DATA_OLD
	say "undo: done" ;;
*) stop "check, go or undo?" ;;
esac
