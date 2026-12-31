#!/bin/busybox sh
# SPDX-License-Identifier: MIT
# Starts macOS from the boot menu. macos.sh [FOLDER]: its files are in FOLDER on Debian's partition, which is only read here: every disk is read-only, and the
# file system is mounted without its journal. Debian itself does not run, but its udev and modules set the hardware up, as they do when Debian
# starts, because macOS's drivers go on from there.
# Exit 1: nothing has been touched, back to the menu. 2: only a restart helps. The reason is the last line of /tmp/macos.txt
FOLDER=${1:-/var/lib/astrocrisp}
R=/newroot
NEEDED="macos.img stage2.sh kexec_load.py stop_dma.ko keep_display.ko"
export PATH=/bin
result=1

now() { cut -d" " -f1 /proc/uptime; }
say() { echo "$*" >> /tmp/macos.txt; echo "    $*" > /dev/tty0; echo "macos: $*" > /dev/kmsg; echo "macos: $(now) $*" > /dev/pmsg0; } 2>/dev/null
feed() { printf . >&3; }
fail() { [ $result = 1 ] && umount $R 2>/dev/null; say "macOS cannot start: $*"; exit $result; }
# Runs a command and feeds the watchdog meanwhile, but not longer than SECONDS
patient() { # patient SECONDS COMMAND...
	limit=$(($1 * 10)); shift
	"$@" >> /tmp/macos.log 2>&1 3>&- &
	job=$!
	while kill -0 $job 2>/dev/null; do
		[ $limit -gt 0 ] || { kill -9 $job; return 124; }
		[ $((limit % 10)) = 0 ] && feed
		usleep 100000; limit=$((limit - 1))
	done
	wait $job
}
# udevadm does nothing in a chroot unless it is told to
in_debian() { chroot $R /usr/bin/env -i SYSTEMD_IGNORE_CHROOT=1 PATH=/usr/local/sbin:/usr/sbin:/usr/bin:/sbin:/bin MENU=1 "$@"; }
partition() { # NAME: its device, when it is there
	for b in $(grep -lx "PARTNAME=$1" /sys/class/block/sd*/uevent 2>/dev/null); do b=${b%/uevent}; echo "/dev/${b##*/}"; return; done
}
settled() { # disks and partitions come one after the other: until none has come for half a second
	same=0; had=
	while [ $same -lt 5 ]; do
		have=$(echo /sys/class/block/sd*)
		[ "$have" = "$had" ] && same=$((same + 1)) || same=0
		had=$have; usleep 100000
	done
}

: > /tmp/macos.txt; : > /tmp/macos.log
n=0
while [ -z "$(partition userdata)" ] && [ $n -lt 150 ]; do [ $((n % 10)) = 0 ] && feed; usleep 100000; n=$((n + 1)); done
from=$(partition userdata)
[ -n "$from" ] || fail "no partition named userdata"
settled
for b in /sys/class/block/sd*; do
	node=/dev/${b##*/}
	[ -b "$node" ] || mknod "$node" b $(tr : ' ' < "$b/dev")
	blockdev --setro "$node"
	[ "$(blockdev --getro "$node")" = 1 ] || fail "$node cannot be made read-only"
done
mkdir -p $R
mount -t ext4 -o ro,noload "$from" $R || fail "$from has no ext4"
cd $R$FOLDER 2>/dev/null || fail "it is not installed ($FOLDER on Debian's partition)"
for f in $NEEDED; do grep -q "  $f\$" SHA256SUMS || { cd /; fail "SHA256SUMS does not have $f"; }; done
cd /
patient 60 in_debian sh -c "cd $FOLDER && sha256sum -c SHA256SUMS"
case $? in
0) ;;
124) fail "checking its files takes too long" ;;
*) fail "a file is damaged: $(grep ': FAILED' /tmp/macos.log | head -n 1)" ;;
esac
say "files are good"

result=2
dmesg -n 1
mount -t debugfs debugfs /sys/kernel/debug 2>/dev/null
for m in proc sys dev; do mount --rbind /$m $R/$m; done
for m in run tmp; do mount -t tmpfs tmpfs $R/$m; done
echo $R/lib/firmware > /sys/module/firmware_class/parameters/path
# The panel goes from the boot loader's settings to Linux's own driver, which keeps the text on it
kill "$(cat /tmp/astro-console.pid 2>/dev/null)" 2>/dev/null
# The cores run at 500 MHz until their supply has its driver, so that comes before all the rest
patient 10 in_debian modprobe -a mt6359-regulator mediatek-cpufreq mtk-cci-devfreq || say "the cores keep the boot loader's speed"
patient 10 in_debian /usr/lib/systemd/systemd-udevd --daemon || fail "udev does not start"
patient 25 in_debian sh -c 'udevadm trigger --type=subsystems --action=add; udevadm trigger --type=devices --action=add; udevadm settle --timeout=20' || say "udev has not finished"
patient 10 in_debian udevadm control --exit
say "hardware is set up"
# astro-wifi looks for them by name, for 10 s each
mkdir -p /dev/disk/by-partlabel
for name in super nvdata; do node=$(partition $name); [ -z "$node" ] || [ -e /dev/disk/by-partlabel/$name ] || ln -s "$node" /dev/disk/by-partlabel/$name; done
if [ -e $R$FOLDER/NO_WIFI ]; then say "without Wi-Fi"; else patient 60 in_debian /usr/local/sbin/astro-wifi && say "Wi-Fi has power" || say "Wi-Fi will not work"; fi
feed
disk=; [ -e $R$FOLDER/macos.disk ] && disk=$FOLDER/macos.disk
say "starting macOS"
patient 25 in_debian sh $FOLDER/stage2.sh $FOLDER/macos.img $disk
fail "$(tail -n 1 /tmp/macos.log)"
