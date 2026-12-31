#!/bin/sh
# On the Astro, as root: stage2.sh IMAGE [DISK]. Starts the image, with its RAM disk, by kexec, after a check that the cores can be switched off.
# The board leaves Debian at once and should be back by itself within about two minutes.
# With MENU=1 it is ../bootmenu/macos.sh that calls: Debian does not run, its disk is read-only, and the menu feeds the watchdog.
set -eu
here=$(dirname "$(readlink -f "$0")")

python3 "$here/kexec_load.py" "$@"
echo "what the modules said at the last start: $(find /var/lib/systemd/pstore -name 'pmsg-ramoops-0' -exec tail -c 300 {} + 2>/dev/null | tr -d '\0')"
echo "cores off and on again, while systemd's 30 s watchdog still runs:"
sync
for n in 7 6 5 4 3 2 1; do echo 0 > /sys/devices/system/cpu/cpu$n/online; done
echo "  online: $(cat /sys/devices/system/cpu/online)"
[ "$(cat /sys/devices/system/cpu/online)" = 0 ] || { echo "not all cores went off: stopping here"; python3 "$here/kexec_load.py" --unload; exit 1; }
for n in 1 2 3 4 5 6 7; do echo 1 > /sys/devices/system/cpu/cpu$n/online; done
echo "  online: $(cat /sys/devices/system/cpu/online)"
# Nothing may go on writing to memory that is macOS's soon (linux/stop_dma.c)
insmod "$here/stop_dma.ko" || { echo "without it Linux's devices could write to macOS's memory: stopping here"; python3 "$here/kexec_load.py" --unload; exit 1; }
# Only until the reset: keep the watchdog on for as long as systemd shuts things down.
[ -n "${MENU:-}" ] || busctl set-property org.freedesktop.systemd1 /org/freedesktop/systemd1 org.freedesktop.systemd1.Manager KExecWatchdogUSec t 30000000
# The panel stays on for the EL2 stub's console (linux/keep_display.c)
if [ -e "$here/keep_display.ko" ]; then
    insmod "$here/keep_display.ko" || echo "the display will be off"
    echo 0 > /sys/class/graphics/fb0/blank || true
fi
# Half of the panel's brightness, where the EL2 stub starts to count (boot/screen.h). The login screen has 11 %, and there the panel is coarser
for b in /sys/class/backlight/*/brightness; do echo 512 > "$b" || true; done
# The GPU stays awake, with its power and clock on, for macOS's driver (kext/astro_gpu.cpp). Nothing slows it down there, so it does not get its
# highest speed. With this one and five busy cores the Astro stays below 60 degrees
gpu=/sys/class/devfreq/13000000.gpu
echo 564000000 > $gpu/max_freq && echo 564000000 > $gpu/min_freq || echo "the GPU's speed is left as it is"
echo on > /sys/bus/platform/devices/13000000.gpu/power/control || echo "no GPU"
sleep 0.2
echo "GPU: $(cat $gpu/cur_freq) Hz"
# macOS keeps the speeds that the cores have now, with the voltages that Linux sets for them. Nothing there slows them down when they
# get hot, so the four fast ones do not get their highest.
speed() { # policy, kHz
    p=/sys/devices/system/cpu/cpufreq/$1
    echo "$2" > "$p/scaling_max_freq" && echo performance > "$p/scaling_governor" || echo "$1 is left as it is"
    sleep 0.2
    echo "$1: $(cat "$p/scaling_cur_freq") kHz"
}
speed policy0 2000000
speed policy4 1548000
# The storage stays on for macOS's driver, only for this one start and only if somebody asked for it with the file KEEP_UFS (linux/keep_ufs.c)
if [ -e "$here/KEEP_UFS" ]; then
    [ -n "${MENU:-}" ] || rm "$here/KEEP_UFS"
    insmod "$here/keep_ufs.ko" && echo "the storage stays on, if all is written" || echo "the storage will be off"
fi
sync
echo "kexec now"
[ -z "${MENU:-}" ] || exec python3 "$here/kexec_load.py" --go
systemctl kexec
