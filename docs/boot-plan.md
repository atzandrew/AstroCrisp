# Choosing between Debian and macOS at power-on

Written 2026-12-31. The user chose A, the small Linux menu. It is built and works in QEMU: [bootmenu/](../bootmenu/README.md). Nothing is flashed.

**Today** the Astro always starts Debian in full, and a script there replaces it with macOS by kexec. So Debian's drivers must first be talked out of the
panel, the storage and DMA, and Debian's root file system is in use up to the last moment.

## What the Astro's own boot loader can do

MediaTek's LK loads a kernel from `boot_a` (40 MiB). It is unlocked. Its menu on the volume keys knows Recovery, Fastboot and Normal, and has no place
for another system. Its two slots (`a`, `b`) are no way to choose, as slot `b` also switches the boot loader and the firmware to copies that nobody has tried here.

## The ways

| | Way | For | Against |
|---|---|---|---|
| A | **A small Linux as the boot menu** in `boot_a`: our kernel and a small RAM disk | Panel, keyboard, touch, storage and a rescue shell work there already. The kernel (16.3 MB) and RAM disk (0.9 MB) of today fit | macOS still starts from hardware that Linux has set up |
| B | **U-Boot** in `boot_a`, loaded by LK | The standard answer, with a menu and boot entries; starts both systems from cold | No support for this chip: clocks, pins, panel and keyboard are ours to write. MediaTek's UFS driver is in it. macOS's drivers must first start everything themselves |
| C | Our own stage, from the EL2 stub and `ufs_host.hpp` | Small, no Linux | A boot loader of our own to look after, for less than U-Boot does |
| D | LK's slots | Nothing to write | See above |
| E | Another LK | | A mistake leaves a board that does not start |

## Recommendation: A now, B later

The menu runs in the first seconds, before any file system is mounted. No key within some seconds starts the default.

- **Debian:** the menu mounts its root and hands over, as the RAM disk in `boot_a` does today. No kexec.
- **macOS:** the menu reads the boot image from the storage, checks its SHA-256 and starts it by kexec. Debian never ran, so nothing of it has to be stopped.
- **Rescue:** a third entry, the shell that is there today.

The kexec stays, but from a program of a few hundred lines whose only task it is, and not out of a running desktop system. The hand-over of panel and storage gets
simpler; stopping DMA and keeping the panel lit are still needed until macOS's drivers start both from cold. So are Debian's modules, which the menu
takes from Debian's partition, only reading.

The boot image is 80 MiB, so it does not fit in `boot_a`. It would lie as a file on a small partition of its own, made together with macOS's in step 4 of
[storage-plan.md](storage-plan.md). The partition table then changes only once, and U-Boot can read the same file later.

B becomes worth its work when macOS needs nothing from Linux any more. The storage driver and the display path can already start their hardware in code; the
first has yet to be tried on the board. Still missing are the supplies for the GPU and Wi-Fi, and the USB port.

## Order

1. The menu as a test, started by kexec from Debian: nothing is flashed. (In QEMU: done, with step 2.)
2. macOS's boot image from Debian's root, read-only, through the menu.
3. Flashing the menu to `boot_a`, with the user's yes. If it fails, the way back is fastboot.
4. The boot image on its own partition, after step 4 of the storage plan.

## Sources

- U-Boot at `1956819` (2026-12-31): `drivers/ufs/ufs-mediatek.c` is there; no MT6873 or MT8192.
  [UFS driver](https://lists.denx.de/pipermail/u-boot/2025-October/600396.html), [later MediaTek work](https://lists.denx.de/pipermail/u-boot/2026-March/613558.html)
- LK's menu and slots: the texts in the Astro's own `lk_a`. Whether fastboot can be reached in every case was not tried for this document.
