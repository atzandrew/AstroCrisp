# Boot menu

A small Linux in `boot_a` that asks for Debian, macOS or a rescue shell, before any file system is mounted. Why this way: [boot-plan.md](../docs/boot-plan.md).
**How to use, change, flash and repair it: [boot-menu-guide.md](../docs/boot-menu-guide.md).**

**Is in the Astro's `boot_a` since 2026-12-31** and works there: picture, keyboard, macOS chosen by key (its desktop about 40 seconds later), and Debian on its own.
The version with Power off and Ctrl+Alt+Backspace is there since the same day; only its countdown to Debian was seen so far.
Not tried there: those two, the volume and power keys, the rescue shell by key, and damaged or missing files. After a kexec from Debian (`try.py`) the panel stays dark, as the menu draws in the
way the boot loader leaves the display.

| Choice | What happens |
|---|---|
| Debian (also without a key, after 5 seconds) | astro-linux618's own init takes over, as without the menu |
| macOS | Debian's partition is mounted read-only, macOS's files there are checked, Debian's udev and modules set the hardware up, then kexec |
| macOS test | The same with a second set of files, `/var/lib/astrocrisp-test`, for example one from `pack.py` without `--from-ufs`: its disk then comes over USB from the computer (Malum's `pi5_netdisk_server.py`), and the installed macOS is left alone |
| Rescue shell | The same init, told to stay: shell over USB at 10.15.21.1 |
| Power off | The panel goes black, then off, and the kernel switches the board off. With the cable in, the boot loader starts it again |
| Ctrl+Alt+Backspace | A restart. Not in the list |

From the choice until macOS's loader starts it takes about 7 seconds: 1 for the checksums, 4 for the hardware, 2 for Wi-Fi. The supply of the cores comes first, as they run at
500 MHz without it.

Up/down or the volume keys, then Enter or the power key; or `1` to `5`, or `d`, `m`, `t`, `r`, `p`. The volume and power keys work with the slider closed.

If macOS's files are missing or damaged, the menu comes back and says so, and Debian starts after 30 seconds. If something fails after Linux's drivers
have the hardware, the reason stays on the screen until the watchdog restarts the Astro, which ends in the menu again. The watchdog runs all the time,
and only a menu that still works feeds it.

| File | What it does |
|---|---|
| `init`, `menu.c`, `macos.sh` | The RAM disk's first program, the menu, the way to macOS |
| `build.py` | Makes the RAM disk, and an image for `boot_a` from one of astro-linux618's: same kernel, device tree and command line |
| `install.sh` | On Debian: puts macOS's files into `/var/lib/astrocrisp`, with `test` as the second word into `/var/lib/astrocrisp-test` |
| `try.py` | On Debian: loads the menu for kexec, to try it without flashing. `astro.menu=60` gives more seconds, `astro.choose=macos` chooses without a key |
| `test.py`, `test_init` | Eleven cases in QEMU, with the Astro's kernel and a real Debian for the Astro |

```sh
python3 bootmenu/build.py --base ../astro-linux618/out/boot-NAME.img     # the one that is in boot_a now
python3 boot/pack.py --machine qemu
python3 bootmenu/test.py DEBIAN-ROOTFS.img                                # about two minutes; or name single cases
```

## What QEMU cannot show

The panel, the volume and power keys, the watchdog, the storage's own controller, and whether macOS finds the display, GPU, Wi-Fi and touch as it does
when it starts out of a running Debian. In QEMU, `stage2.sh` runs without `stop_dma.ko`, which only loads on the Astro.

macOS's files are on Debian's partition for now, and Debian's programs set the hardware up. So this needs a Debian that is whole. Both end when macOS has
its own partition and its drivers start the hardware themselves.
