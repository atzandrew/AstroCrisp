# AstroCrisp

An attempt to run macOS (desktop macOS, not iOS or iPadOS) on the bare metal of the Planet Computers
Astro Slide 5G, which has a MediaTek Dimensity 800 (MT6873).

**Status (2026-12-30): on the Astro, macOS 27.2.1 boots to its root shell, on five of its eight cores. Its console is on the Astro's
screen, and the Astro's own keyboard types into it. It is on a USB cable, too. The same cable is macOS's network, `en0`. macOS programs can draw on the screen.
Recovery's graphical screen appears, drawn by macOS's own window server with the Astro's GPU. That runs at about 37 pictures a second.
An installed macOS starts, too, from a disk image on the computer at the other end of the cable, and shows its desktop. The touchscreen is
its mouse and the Astro's keyboard its keyboard. Nothing is on the Astro's own storage yet.**
Under Debian, Apple's window server shaders draw correctly on the Astro's GPU. In macOS a test program does the same through our own kernel driver, and shows a moving picture on the panel. Metal works well enough for the window server, with [a plug-in](gpu/metal/README.md) from Project Malum and kuudori.

It builds on [Project Malum](https://github.com/Cam396/ProjectMalum) (MIT), which runs macOS 27.2.1 on the
Raspberry Pi 5. The Pi's Cortex-A76 is also the Astro's big core. Malum has experimental ports to RK3588
boards, which pair A76 and A55 cores as the Astro does. Those ports are our template.

| Document | Contents |
|---|---|
| [docs/first-boot-plan.md](docs/first-boot-plan.md) | How to get from nothing to a macOS shell, in stages |
| [docs/gpu-plan.md](docs/gpu-plan.md) | Graphics: what can be reused, the steps, results so far |
| [docs/hardware.md](docs/hardware.md) | Addresses, memory map and firmware behaviour, with sources |
| [boot/](boot/README.md) | The loader, the EL2 stub, and the script that makes the boot image |
| [kext/](kext) | Our drivers inside macOS's kernel: `en0`, the display and the GPU. `build.py` puts them in, with Malum's build script |
| [macos/](macos/README.md) | Small test programs for macOS, built on Linux |
| [linux/](linux) | A small module for Debian on the Astro that leaves the panel on for macOS (GPL-2.0) |
| [gpu/shader-check](gpu/shader-check/README.md) | Compiles Apple's shaders for the Mali-G57 on Linux |
| [gpu/device-test](gpu/device-test/README.md) | Draws with Apple's shaders on the Astro's GPU under Debian and checks the pixels |
| [gpu/macos](gpu/macos/README.md) | The same in macOS, and a moving picture on the panel; built on Linux |
| [AGENTS.md](AGENTS.md) | Rules for working in this repo |

## What you need

- An Astro Slide with an unlocked bootloader, running
  [astro-linux618](https://github.com/atzandrew/astro-linux618)
- Your own copy of the macOS 27.2.1 (`26B131`) IPSW from Apple

No Apple files are in this repo, and images built from them must not be shared. Apple's licence only allows
macOS on Apple hardware.
