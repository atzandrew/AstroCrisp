# AstroCrisp

An attempt to run macOS (desktop macOS, not iOS or iPadOS) on the bare metal of the Planet Computers
Astro Slide 5G, which has a MediaTek Dimensity 800 (MT6873).

**Status (2026-12-30): the Astro's boot image starts macOS 27.2.1 to its root shell in QEMU, on a virtual machine set up
like the Astro. On the Astro itself macOS 27.2.1 boots to its root
shell, on one core, and takes commands live over a USB cable. No screen, network or storage yet.**
Apple's desktop shaders compile for the Astro's GPU, but have not run on it.

It builds on [Project Malum](https://github.com/Cam396/ProjectMalum) (MIT), which runs macOS 27.2.1 on the
Raspberry Pi 5. The Pi's Cortex-A76 is also the Astro's big core. Malum has experimental ports to RK3588
boards, which pair A76 and A55 cores as the Astro does. Those ports are our template.

| Document | Contents |
|---|---|
| [docs/first-boot-plan.md](docs/first-boot-plan.md) | How to get from nothing to a macOS shell, in stages |
| [docs/gpu-plan.md](docs/gpu-plan.md) | Graphics: what can be reused, the steps, results so far |
| [docs/hardware.md](docs/hardware.md) | Addresses, memory map and firmware behaviour, with sources |
| [boot/](boot/README.md) | The loader, the EL2 stub, and the script that makes the boot image |
| [gpu/shader-check](gpu/shader-check/README.md) | Compiles Apple's shaders for the Mali-G57 on Linux |
| [AGENTS.md](AGENTS.md) | Rules for working in this repo |

## What you need

- An Astro Slide with an unlocked bootloader, running
  [astro-linux618](https://github.com/atzandrew/astro-linux618)
- Your own copy of the macOS 27.2.1 (`26B131`) IPSW from Apple

No Apple files are in this repo, and images built from them must not be shared. Apple's licence only allows
macOS on Apple hardware.
