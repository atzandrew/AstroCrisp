# The boot menu: how to use, change and repair it

For whoever works on the Astro next, person or model. Why it is built this way: [boot-plan.md](boot-plan.md). The code: [bootmenu/](../bootmenu/README.md).

## In short

- The Astro's boot loader (LK) starts whatever is in the partition `boot_a`. There is our menu: the Linux kernel of astro-linux618 with a small RAM disk.
- Without a key it starts Debian after 5 seconds. **Any key stops the countdown for good**: the menu then waits until something is chosen.
- It mounts nothing before a choice. macOS starts by kexec out of the menu; Debian never runs for that, but its partition must be whole.
- The watchdog runs all the time. A menu that hangs ends in a restart after about half a minute.

## Using it

| Key | Effect |
|---|---|
| Up/down, volume keys | move |
| Enter, power key (short) | take the marked entry. **Holding the power key resets the Astro** |
| `1` / `D` | Debian |
| `2` / `M` | macOS, from the built-in storage |
| `3` / `T` | macOS test: a second set of files, meant for a macOS whose disk comes over USB from the computer |
| `4` / `R` | Rescue shell |
| `5` / `P` | Power off |
| Ctrl+Alt+Backspace | restart |

- After a minute without a key the panel goes dark. The next key only lights it, except letters, numbers and Ctrl+Alt+Backspace, which count at once.
- **Power off with the cable in does not last**: the boot loader sees the charger and starts the system again, so the menu comes back. Unplug first.
- Ctrl+Alt+Backspace belongs to the menu. It does nothing in Debian, macOS or the rescue shell, nor once a choice is made.
- macOS takes about 7 seconds until its loader starts, and about 40 until the desktop.

**Rescue shell**, over the USB cable, as root and without a password: `telnet 10.15.21.1`, or for scripts `nc 10.15.21.1 2323` with commands on its input. It has only busybox. `reboot -f` leaves it.

## Where things are

| Place | What |
|---|---|
| `boot_a` | the menu: kernel, device tree, RAM disk |
| Debian: `/var/lib/astrocrisp` | macOS's files for entry 2: `macos.img`, `stage2.sh`, `kexec_load.py`, `stop_dma.ko`, `keep_display.ko`, `SHA256SUMS` |
| Debian: `/var/lib/astrocrisp-test` | the same for entry 3 |
| Debian: `/var/lib/astro-boot/state` | Debian's tripwire, see below |

Entry 2 does not read a kernel from macOS's own partition. **A new kernel, driver, `stage2.sh` or `kexec_load.py` only counts after `install.sh` has put it into these folders.**

## Tasks

**Give macOS a new kernel or driver.** Make the image with `boot/pack.py` (`--from-ufs` with `--ufs-write` for entry 2; without them for the disk over USB). Put the five files
into a folder on Debian, then as root there:

```sh
sh install.sh FOLDER          # entry 2, macOS
sh install.sh FOLDER test     # entry 3, macOS test: try new things here first
```

Entry 3 with a disk over USB needs Malum's `pi5_netdisk_server.py` running on the computer, and the cable.

**Change the menu.** Entries and keys are the table and `meaning()` in `menu.c`; what a choice does is the `case` in `init`; the way to macOS is `macos.sh`.

```sh
python3 bootmenu/build.py --base ../astro-linux618/out/boot-NAME.img   # the kernel that is in boot_a now
python3 boot/pack.py --machine qemu
python3 bootmenu/test.py DEBIAN-ROOTFS.img [CASE...]                     # all cases, or some
```

A new entry moves the numbers behind it and the number of steps in the case "keys".

**Try it on the Astro without flashing.** On Debian as root, with `build/bootmenu/kernel` and `ramdisk.gz`:

```sh
python3 try.py kernel ramdisk.gz astro.menu=60 && systemctl kexec      # astro.choose=macos chooses without a key
```

The panel stays dark in this way, which is no fault. Any reset goes back to what is in `boot_a`.

**Flash it.** Only with the user's yes, each time. On Debian as root: check that `/dev/disk/by-partlabel/boot_a` is 41943040 bytes and that Debian runs from slot `_a`; compare the
image's SHA-256 after copying; `blockdev --setrw`, `dd`, `blockdev --setro` on that partition only (Debian's start makes all but its own read-only); read it back and compare;
`sync`; restart only if it is the same.

## When something is wrong

| Seen | Reason and way out |
|---|---|
| The menu stays and does not count | a key was pressed. Choose something |
| "macOS cannot start: ..." and the menu again | the files are missing or damaged; nothing was touched. Run `install.sh` again |
| "The Astro restarts in half a minute" | it failed after Linux's drivers had the hardware. The line above says why. It restarts into the menu |
| Debian's start ends in the rescue shell | **the tripwire**: the last start of Debian did not get to the end (`state` was not `OK`), for example because it was restarted too early. `reboot -f` there; the next start is normal. In scripts, wait for `OK` before restarting Debian |
| Wi-Fi missing in macOS | the chip is powered by Debian's `astro-wifi` during `macos.sh`, not by macOS |
| No USB link after a restart | if the computer sees the gadget but the link has no carrier, the Astro is most likely **waiting in the menu**, which does not open the link: press `D`, also when the screen is dark. Else replug the cable; last, hold the power key |
| The menu itself does not come | fastboot, with an image from astro-linux618 or an earlier `boot-menu.img` |

**Logs.** `dmesg` in Debian shows the menu's lines (`bootmenu:`) when Debian was started by it. A failed start of macOS writes to pmsg, which Debian saves in `/var/lib/systemd/pstore`.
**Those files can be old ones with a new date**: check that the lines belong to the run in question. In the rescue shell of the same start, `/tmp/macos.txt` and `/tmp/macos.log` are the originals.

## Do not

- write to any other partition from the menu; everything but Debian's own stays read-only
- write to the PMIC, above all not register `0xa12`: it holds the reset by the power key, the last way out. Switching off goes through the kernel's own driver (`mt6359-poweroff`)
- take the watchdog's food out of the menu's loop into a program of its own: then a menu that hangs would hang for good
