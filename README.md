# AstroCrisp

An attempt to run macOS (desktop macOS, not iOS or iPadOS) on the bare metal of the Planet Computers
Astro Slide 5G, which has a MediaTek Dimensity 800 (MT6873).

**Status (2026-12-31): on the Astro, an installed macOS 27.2.1 runs with its desktop, on all eight cores. Debian starts it by kexec, and its
disk is an image on the computer at the other end of the USB cable: nothing is on the Astro's own storage yet. These work with our own
drivers: the screen at its real size, the GPU through [a Metal plug-in](gpu/metal/README.md) from Project Malum and kuudori, touch with
all fingers, the keyboard, Wi-Fi (802.11ac), battery and charging, temperatures, the watchdog, and network and disk over USB. macOS gets 6 of
the 8 GB of memory; that ran for a few minutes so far. Sound still has gaps, and there is no Bluetooth, camera or modem.**
[docs/bringup.md](docs/bringup.md) lists each part, what works and what is missing.

It builds on [Project Malum](https://github.com/Cam396/ProjectMalum) (MIT), which runs macOS 27.2.1 on the
Raspberry Pi 5. The Pi's Cortex-A76 is also the Astro's big core. Malum has experimental ports to RK3588
boards, which pair A76 and A55 cores as the Astro does. Those ports are our template.

| Document | Contents |
|---|---|
| [docs/first-boot-plan.md](docs/first-boot-plan.md) | How to get from nothing to a macOS shell, in stages |
| [docs/bringup.md](docs/bringup.md) | Every part of the device: what works, what is still to do |
| [docs/gpu-driver-design.md](docs/gpu-driver-design.md) | The design of a native Metal and kernel driver for the GPU |
| [docs/gpu-plan.md](docs/gpu-plan.md) | Graphics: what can be reused, the steps, results so far |
| [docs/storage-plan.md](docs/storage-plan.md) | The own storage: how writing is kept to macOS's partitions, what is tested, the steps on the board |
| [docs/boot-plan.md](docs/boot-plan.md) | Choosing between Debian and macOS at power-on: the ways and a recommendation |
| [docs/boot-menu-guide.md](docs/boot-menu-guide.md) | The boot menu on the Astro: using, changing, flashing and repairing it |
| [docs/hardware.md](docs/hardware.md) | Addresses, memory map and firmware behaviour, with sources |
| [boot/](boot/README.md) | The loader, the EL2 stub, and the script that makes the boot image |
| [bootmenu/](bootmenu/README.md) | A menu for Debian, macOS and a rescue shell, for `boot_a` |
| [kext/](kext) | Our drivers inside macOS's kernel, with their host tests. `build.py` puts them in, with Malum's build script |
| [macos/](macos/README.md) | Small test programs for macOS, built on Linux |
| [linux/](linux) | Small modules for Debian on the Astro, for the moment before macOS starts: they leave the panel and the storage on and stop DMA (GPL-2.0) |
| [gpu/shader-check](gpu/shader-check/README.md) | Compiles Apple's shaders for the Mali-G57 on Linux |
| [gpu/device-test](gpu/device-test/README.md) | Draws with Apple's shaders on the Astro's GPU under Debian and checks the pixels |
| [gpu/macos](gpu/macos/README.md) | The same in macOS, and a moving picture on the panel; built on Linux |
| [gpu/shader-test](gpu/shader-test/README.md) | Compares shaders on the GPU with the same on a processor |
| [gpu/job-check](gpu/job-check/README.md) | Refuses GPU jobs that can't work, with the reason, before the GPU gets them |
| [gpu/replay](gpu/replay/README.md) | Records the GPU jobs of macOS programs and does them again under Debian |
| [gpu/native](gpu/native/README.md) | The lower half of a GPU driver of our own, not in use by the desktop yet; its Metal plug-in is in `gpu/plugin` |
| [gpu/metal-test](gpu/metal-test/README.md) | Tests Metal in macOS |
| [gpu/profile](gpu/profile) | Shows what the GPU's time goes into |
| [AGENTS.md](AGENTS.md) | Rules for working in this repo |

## What you need

- An Astro Slide with an unlocked bootloader, running
  [astro-linux618](https://github.com/atzandrew/astro-linux618)
- Your own copy of the macOS 27.2.1 (`26B131`) IPSW from Apple

No Apple files are in this repo, and images built from them must not be shared. Apple's licence only allows
macOS on Apple hardware.

## Licence

Each new source file names its licence at the top, mostly MIT. The modules in [linux/](linux) and the panel's start values in
`boot/panel_settings.h`, which come from the kernel of the Astro, are GPL-2.0.
