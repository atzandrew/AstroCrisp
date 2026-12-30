# First boot plan

**Goal:** macOS 27.2.1's kernel starts on one core of the Astro, mounts Apple's restore RAM disk, and a shell runs a
few commands whose output we can read. No storage, no display, no flashing.

Written 2026-12-30 against Malum commit `add7cab1`. Nothing here has been run on the Astro. Addresses are explained
in [hardware.md](hardware.md).

## The approach

```
Debian on the Astro
  -> kexec
     -> loader     copies everything into place, starts the watchdog
        -> EL2 stub    answers Apple's hypervisor calls, keeps the log
           -> macOS kernel at EL1, on CPU 0
              -> restore RAM disk -> shell
...watchdog reset -> Debian -> read the log
```

**Start with kexec, not from LK.** Malum's RK3588 image has the header of an arm64 Linux `Image`, so Linux should be
able to start it directly. This avoids three problems: the image does not fit in the 40 MiB `boot_a`, nothing has to
be flashed, and every reset goes back to Debian.

**Log to RAM.** There is no known serial port, and the panel does not show plain framebuffer writes. The pstore area
survives a watchdog reset, and Linux already reads it at the next boot.

**Use the memory above 4 GiB.** The low 4 GiB is full of firmware areas. macOS gets one block of about 4 GiB, half of
the Astro's RAM. That is enough for a shell and will be tight for a desktop.

## Memory layout

| What | Address |
|---|---|
| EL2 stub | `0x78000000` |
| Copy of the Linux device tree, for our drivers | `0x78200000` |
| Log | `0x4d09f000` (pstore console zone) |
| macOS memory | `0x140f04000` to `0x23fffc000`, 4080 MiB |
| - trust cache | `0x140f04000` |
| - kernel | `0x141004000`, entered at `0x143ed0480` |
| - Apple device tree | `0x146200000` |
| - `boot_args` | `0x146280000` |
| - RAM disk | `0x146400000` |

The kernel needs the same offset within 32 MiB as its virtual address. `0x140f04000` satisfies that. The distances
inside the block are the RK3588 port's. kexec chooses where the packed image itself goes, so the loader must check
that it overlaps none of these, as the RK3588 loader does.

## What changes from the RK3588 port

| Part | Change |
|---|---|
| Entry | The device tree address arrives in `x0`, as with U-Boot. No change expected |
| **Virtualization mode** | Linux uses VHE, and kexec leaves `HCR_EL2.E2H` set. While it is set, `*_EL1` register accesses at EL2 go to the EL2 registers. The loader must clear E2H and TGE, then `isb`, before anything else touches system registers |
| Watchdog | The loader starts it before copying. See below |
| Log output | RAM instead of a 16550 |
| `/arm-io` | Range `0x0c000000`, size `0x14000000` |
| GIC | Addresses from hardware.md. Keep the RK3588 patch that takes the timer as an IRQ, and the trap for Group 0 registers: security is on here too |
| Timer | 13,000,000 Hz in the root and CPU nodes |
| RAM | The RK3588 code treats `0xf0000000`-`0xffffffff` as devices and has its own bank addresses. Use a fixed layout first, checked against the device tree's reserved areas |

### Console

Apple's kernel sends each character through a small PL011 function. Malum's RK3588 port already patches those functions.
Here, "send byte" becomes an `hvc` with its own number, and the EL2 stub appends the character to the pstore zone. EL2 runs
with its MMU off, so the bytes go to memory and not into a cache. "Ready to send" always says yes. No function may
touch UART0, because its clock could be off and the access could hang the bus.

**Input works the same way.** The stub answers "receive byte" from a short script packed into the image. That gives
the shell commands to run without a keyboard driver:

```
uname -a
sysctl hw.memsize hw.ncpu
ls /
```

### Watchdog

The watchdog allows 31 s at most, and a boot can take longer. The stub feeds it whenever the kernel prints or waits for an interrupt
(trapped `WFI`), but only for the first 3 minutes. After that it stops feeding. So a hang resets within 31 s, and a
working boot also ends by itself and brings Debian back.

## Stages

Each stage has a pass condition. Do not go on without it.

### 0. Preparation on the computer

- Fork Malum, and add `drivers/experimental/mt6873/` and `boards/experimental/astro-slide/`, following its
  `docs/BOARDS.md`.
- Install `qemu-system-aarch64`. Malum's scripts call `aarch64-linux-gnu-gcc`; on an arm64 host the native GCC needs
  that name.
- Extract the files from the IPSW, translate the kernel, inject the shim.

**Pass:** Malum's own `boot_vma2_qemu.py` reaches the shell.

**Passed on 2026-12-30**, with Malum `add7cab` unchanged and QEMU 11.1.2 on an arm64 Linux computer. The prompt came
after 7 seconds, and `uname`, `sysctl` and `ls` ran. It also reached the shell with `-cpu cortex-a55`, the
type of core the Astro starts on. QEMU does not model that core's caches or errata, so this only shows that the
instructions are there. The `mt6873` and `astro-slide` folders are not made yet. They belong to stage 1.

### 1. The Astro's differences, in QEMU

Change one thing at a time from the working setup: one core, 13 MHz timer, no ITS, 4080 MiB of RAM, console through `hvc`, input
from the script.

**Pass:** the script's output is in the RAM log. This answers most of the open questions without the device.

### 2. kexec and the log, without macOS

Test image: loader and EL2 stub only. It clears E2H, prints the CPU registers to the log, starts the watchdog and stops.

Check `CONFIG_KEXEC=y` in the running kernel's `/proc/config.gz`. Then kexec the normal Astro kernel, to test kexec by itself. It needs seven cores to go offline through the vendor's PSCI, which has not been
tried here. If that fails, start Linux with `maxcpus=1`.

**Pass:** the board resets by itself, Debian comes back, and pstore has our text. It must show EL2, MPIDR 0, 13 MHz
and 16 KiB page support (`ID_AA64MMFR0_EL1.TGran16` = 1) on the A55.

### 3. The kernel's first lines

The full image without a RAM disk, on one core.

**Pass:** the log shows the Darwin version, then the kernel waiting for a root disk, with timestamps that keep advancing.

### 4. The shell

Add Apple's restore RAM disk (about 360 MiB) and its trust cache.

**Pass:** the output of the three commands is in the log, in 3 of 3 boots.

## After the first shell

1. **More cores.** The four A55s, then the A76s. The cores are numbered in Aff1, which Malum notes Apple's GIC driver does not expect.
   macOS also expects matching cores in a virtual machine, and the two types have different instruction caches.
2. **Screen.** Send frames through the display path that Linux or LK set up, then a proper driver. Keep the OLED blank when idle.
3. **Keyboard.** i2c8 and the AW9523.
4. **Storage.** UFS, read-only first.
5. **USB, touch, Wi-Fi, GPU.** Separate projects. For the GPU see the [GPU plan](gpu-plan.md): the
   shader part of Malum's Mali-G610 driver carries over, its kernel part does not.

Starting without Linux comes last. It needs a small first stage in `boot_a` that loads the rest from UFS.

## Risks

| Risk | Why it matters | Found in stage |
|---|---|---|
| No ITS | Malum describes one on every GICv3 machine so far. Apple's driver may insist on it | 1 |
| 13 MHz timer | Malum changed the Pi's to 24 MHz because some macOS deadlines assume it. QEMU reaches a shell at 62.5 MHz, so a shell should work; the desktop may misbehave. The Astro's rate may not be changeable | 1, and later |
| Vendor PSCI cannot take cores offline | kexec refuses to run | 2 |
| Devices still writing to memory after kexec | Random corruption. Use a minimal Linux with display, Wi-Fi and video modules not loaded | 2, 3 |
| Vendor TF-A resets on an unexpected access | One RK3588 vendor TF-A does, without a message | 3 |
| 4 GiB for macOS | Tight for a desktop | later |
