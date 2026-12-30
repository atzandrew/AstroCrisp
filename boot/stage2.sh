#!/bin/sh
# On the Astro, as root: stage2.sh IMAGE [DISK]. Starts the image, with its RAM disk, by kexec, after a check that the cores can be switched off.
# The board leaves Debian at once and should be back by itself within about two minutes.
set -eu
here=$(dirname "$(readlink -f "$0")")

python3 "$here/kexec_load.py" "$@"
echo "cores off and on again, while systemd's 30 s watchdog still runs:"
sync
for n in 7 6 5 4 3 2 1; do echo 0 > /sys/devices/system/cpu/cpu$n/online; done
echo "  online: $(cat /sys/devices/system/cpu/online)"
[ "$(cat /sys/devices/system/cpu/online)" = 0 ] || { echo "not all cores went off: stopping here"; python3 "$here/kexec_load.py" --unload; exit 1; }
for n in 1 2 3 4 5 6 7; do echo 1 > /sys/devices/system/cpu/cpu$n/online; done
echo "  online: $(cat /sys/devices/system/cpu/online)"
# Only until the reset: keep the watchdog on for as long as systemd shuts things down.
busctl set-property org.freedesktop.systemd1 /org/freedesktop/systemd1 org.freedesktop.systemd1.Manager KExecWatchdogUSec t 30000000
# The panel stays on for the EL2 stub's console (linux/keep_display.c)
if [ -e "$here/keep_display.ko" ]; then
    insmod "$here/keep_display.ko" || echo "the display will be off"
    echo 0 > /sys/class/graphics/fb0/blank || true
fi
# The GPU stays awake, with its power and clock on, for macOS's driver (kext/astro_gpu.cpp)
echo on > /sys/bus/platform/devices/13000000.gpu/power/control || echo "no GPU"
sync
echo "kexec now"
systemctl kexec
