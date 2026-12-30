# AstroCrisp

An attempt to run macOS (desktop macOS, not iOS or iPadOS) on the bare metal of the Planet Computers
Astro Slide 5G, which has a MediaTek Dimensity 800 (MT6873).

**Status (2026-12-30): planning. Nothing has booted yet.**

It builds on [Project Malum](https://github.com/Cam396/ProjectMalum) (MIT), which runs macOS 27.2.1 on the
Raspberry Pi 5. The Pi's Cortex-A76 is also the Astro's big core. Malum has experimental ports to RK3588
boards, which pair A76 and A55 cores as the Astro does. Those ports are our template.

| Document | Contents |
|---|---|
| [docs/first-boot-plan.md](docs/first-boot-plan.md) | How to get from nothing to a macOS shell, in stages |
| [docs/hardware.md](docs/hardware.md) | Addresses, memory map and firmware behaviour, with sources |
| [AGENTS.md](AGENTS.md) | Rules for working in this repo |

## What you need

- An Astro Slide with an unlocked bootloader, running
  [astro-linux618](https://github.com/atzandrew/astro-linux618)
- Your own copy of the macOS 27.2.1 (`26B131`) IPSW from Apple

No Apple files are in this repo, and images built from them must not be shared. Apple's licence only allows
macOS on Apple hardware.
