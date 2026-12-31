# First boot plan

**Goal:** macOS 27.2.1's kernel starts on one core of the Astro, mounts Apple's restore RAM disk, and a shell runs a
few commands whose output we can read. No storage, no display, no flashing. (Done; network and screen came after it, below.)

Written 2026-12-30 against Malum commit `add7cab1`. Stages 0 and 1 have
passed in QEMU. On the Astro, stage 2 has passed
and macOS runs commands in its shell (stage 4, once so far). Addresses are explained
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
| RAM in place of devices: the hypervisor's description, serial port, clock | `0x7c000000` |
| Text for the panel | `0x70000000` |
| macOS's three pictures for the panel | `0x71000000` |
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

The watchdog allows 31 s at most, and a boot can take longer. The stub feeds it whenever the kernel prints or asks for
input, but only for the first 3 minutes. In QEMU the longest time between two feeds is 0.7 s. After that it stops feeding. So a hang resets within 31 s, and a
working boot also ends by itself and brings Debian back.

## Stages

Each stage has a pass condition. Do not go on without it.

### 0. Preparation on the computer

- Check out Malum at the pinned commit.
- Install `qemu-system-aarch64`. Malum's scripts call `aarch64-linux-gnu-gcc`; on an arm64 host the native GCC needs
  that name.
- Extract the files from the IPSW, translate the kernel, inject the shim.

**Pass:** Malum's own `boot_vma2_qemu.py` reaches the shell.

**Passed on 2026-12-30**, with Malum `add7cab` unchanged and QEMU 11.1.2 on an arm64 Linux computer. The prompt came
after 7 seconds, and `uname`, `sysctl` and `ls` ran. It also reached the shell with `-cpu cortex-a55`, the
type of core the Astro starts on. QEMU does not model that core's caches or errata, so this only shows that the
instructions are there. Our code is in [`boot/`](../boot/README.md) of this repo, so Malum needs no fork.

### 1. The Astro's differences, in QEMU

Change one thing at a time from the working setup: one core, 13 MHz timer, no ITS, 4080 MiB of RAM, console through `hvc`, input
from the script.

**Pass:** the script's output is in the RAM log. This answers most of the open questions without the device.

**Passed on 2026-12-30**, 5 of 5 runs of the same image (one of them on a machine with a single core), 5 s from the EL2 stub to the end of the script.
[`boot/run_qemu.py`](../boot/README.md) has all the differences at once: a Cortex-A55 at 13 MHz with seven more cores
that stay off, 8 GB at the Astro's addresses, a GICv3 with security on and no ITS, and an entry with VHE on. It found
three things that would have failed on the Astro:

- `AppleVirtualPlatform` reads `0x400000` and writes `0x4ffff8`, which belong to Apple's hypervisor. The Astro has no
  RAM there. Both now go to a page of our own.
- Without a clock chip the kernel waits a minute for one and says nothing, longer than the watchdog's 31 s. It now
  finds a PL031 clock, which is a page of RAM whose seconds the EL2 stub counts. The time is that of packing the image.
- The kernel does not need a GICv3 to have an ITS.

QEMU cannot show: the caches and errata of the real cores, the vendor's TF-A, devices that Linux leaves running, and
whether MediaTek's bus objects to an access.

### 2. kexec and the log, without macOS

The real loader and the real EL2 stub start [`probe.c`](../boot/probe.c) at EL1 in the kernel's place. It has nothing
from Apple. It checks 16 KiB page support, the 13 MHz timer, a 16 MiB copy, one word in every 16 MiB of macOS's memory,
the timer's interrupt through the GIC, and the script's input. Then it says each second that it is alive. After 10 s the
stub stops feeding the watchdog, which resets the board up to 31 s later.

[`stage2.sh`](../boot/stage2.sh) first switches seven cores off and on again under Debian, where systemd's watchdog still
helps if the vendor's PSCI hangs. kexec needs that, and it has not been tried here.

**Pass:** the board resets by itself, Debian comes back, and pstore has our text with `ALL CHECKS PASSED`.

**Run on the Astro on 2026-12-30: it works, with one FAIL that was the test's own mistake.** Debian was reachable again
about two minutes after the start, without a hand on the device, and pstore had the whole log.

| Seen on the device | |
|---|---|
| Cores 1-7 off and on by PSCI, then kexec | work |
| State after kexec | EL2, `HCR_EL2` = `0x48800003a` (VHE on), MMU and data cache off |
| Core | Cortex-A55 r2p0, MPIDR `0x81000000`, 13 MHz |
| `ID_AA64MMFR0_EL1` | `0x101122`: 16 KiB pages, 40 bits of address |
| Cleaning the caches over 4080 MiB | 3.5 s |
| Copying 16 MiB | 0.24 s, so about 7 s for the whole macOS image |
| macOS's memory | the pattern was whole, and every sampled word kept its value |
| GIC | `GICD_CTLR` = `0x12`; the virtual timer arrives as INTID 27 in Group 1 |
| Watchdog | fed for 10 s; the last line in the log is from second 40 |

The check of the timer said FAIL because the interrupt came after 9,999 us and the test wanted 10,000. The test had
started its own clock after the timer. This is corrected and passes in QEMU; the corrected test has not run on the device.

### 3. The kernel's first lines

The full image without a RAM disk, on one core.

**Pass:** the log shows the Darwin version, then the kernel waiting for a root disk, with timestamps that keep advancing.

### 4. The shell

Add Apple's restore RAM disk (about 360 MiB) and its trust cache.

**Pass:** the output of the three commands is in the log, in 3 of 3 boots.

**First try on the Astro, 2026-12-30, stages 3 and 4 in one:** macOS booted to `localhost:/ root#` and stopped there, before
the first typed character. The watchdog brought Debian back.

The cause: Linux at EL2 sets EOImode in `ICC_CTLR_EL1` ("Using split EOI/Deactivate mode" in its log), and Apple's kernel
leaves that bit as it is. Each interrupt then stays active for ever, so the kernel's timer ticked once, and everything
stopped as soon as the shell had to wait. With this bit set, QEMU stops at the same line. The EL2 stub now puts the GIC
back into its state after a reset, and the script passes in QEMU, 3 of 3 runs with the bit set before.

This can affect any board that starts macOS by kexec from a Linux at EL2.

**Second try:** it stopped earlier, right after Apple's interrupt driver started. The driver turns on all of the core's private
interrupts, 16 to 31. The longer stage 2 test found that eight of them are always asserted on the Astro: 16 to 21, 24 and
31. Nobody handles them, so the core never left the interrupt path. In the first try EOImode had hidden this. `pack.py`
now has the driver turn on only 27, the timer.

**Third try: it works.** The three commands ran, 3.1 s after the EL2 stub started the kernel:

```
localhost:/ root# uname -a
Darwin localhost 27.2.0 Darwin Kernel Version 27.2.0: ... root:xnu-13432.41.4~25/RELEASE_ARM64_VMAPPLE arm64
localhost:/ root# sysctl hw.memsize hw.ncpu
hw.memsize: 4279205888
hw.ncpu: 1
```

macOS then ran until the 3 minutes were over, never more than 0.6 s without a call to the stub, and the watchdog brought
Debian back. The later boots on the same day, with the USB console, the network and
the screen added, all reached the shell, too. So this stage has passed.

## After the first shell

The order is by what a usable setup needs first. The next steps, decided on 2026-12-30:

- a display driver in macOS, whose buffers the GPU can draw into later (done, 2026-12-30)
- one short try at Recovery's screens without the GPU, and no workarounds if it fails
- the GPU's kernel driver and Metal plug-in ([GPU plan](gpu-plan.md))
- the full macOS over the network, with touch

USB host mode waits, because the port cannot be a host and carry the console and the network at once.

1. **USB, with the Astro as the device.** Its port is in device mode when Linux hands over, so this needs no hub, no
   adapter and no 5 V from the Astro.
   - **A serial console first,** in the EL2 stub (`boot/usb.h`), so the macOS side needs no driver. It gives a live shell.
     **It works on the Astro (2026-12-30)** with the stage 2 test program: high speed, and texts of 1 to
     4000 bytes came back whole. With macOS it is a live root shell: `boot/console.py` on the computer.
   - **Ethernet over the same cable. It works on the Astro (2026-12-30).** Apple's kernel has the function for it
     (`AppleUSBDeviceNCM`), but no driver for this controller. So the EL2 stub is the USB adapter (CDC ECM), and a small kext
     of our own is `en0` and shares two rings of frames with it. 200 of 200 full pings, files in both directions with the
     right checksums, 2.3 MB/s.
   - **The controller moves the frames itself (DMA): 36 MB/s to macOS and 28 MB/s from it (2026-12-30, 100 MiB each way).** Debian on the
     Astro does 38 and 42 over the same cable. 200 MiB sent through macOS and back came back whole. Each slot of the rings has a descriptor of
     the controller's own queues ("QMU"), and the stub only hands them over. macOS still polls, without a sleep while frames move. Under full
     load macOS's output ring fills up now and then (1634 of 327177 frames), and TCP sends those again. Interrupts are for later.
     After the cable was out for 7 seconds, the network came back by itself, at the same speed.
2. **USB host.** The controller is a standard xHCI one (Linux uses `xhci-mtk`), and macOS's kernel has Apple's xHCI
   driver, hubs, keyboards, storage and network adapters (CDC ECM and NCM, ASIX). Malum has already attached that driver to
   a controller that is not a real PCI device, on the Pi 5 (its `docs/APPLE-USB-STACK.md`). We need the glue for MediaTek's
   port logic, the switch to the host role, and 5 V on the port from the MT6360.
3. **Storage.** An installed macOS needs a disk. A USB drive avoids the UFS, which holds Debian and the calibration data.
   UFS itself comes later, read-only first.
4. **Screen.** **The console works on the panel (2026-12-30):** Linux leaves the display on, and the EL2 stub draws the text
   and sends the pictures (`boot/screen.h`). It shows everything from the kernel's first line, also a panic.
   **macOS programs draw on it, too (2026-12-30):** `kext/astro_display.cpp` gives macOS an IOMobileFramebuffer of 2340 x 1080,
   with Malum's service for the RK3588. A test program (`macos/picture.c`) showed 663 pictures in 20 s through Apple's own
   library, without an error. The CPU copies and turns each picture. The first one took 34 ms, so 33 a second is about the
   limit until the GPU draws them. The panel link needs 16 ms.
   `IOMobileFramebufferGetMainDisplay` finds it: that needs a `display-subsystem` node in the device tree. The display is a
   built-in one for macOS. Its size does not come from `DisplayAttributes`, which macOS only reads for external displays, but from the
   framebuffer's call 29, `GetDisplayArea`: two floats in inches, for the panel as it is built, upright. Without a believable answer
   Control Center counts display modes in an endless loop and fills the memory.
   **It is a Retina display:** macOS draws 2340 x 1080 pixels and everything is as large as on a screen of 1170 x 540. System Settings
   offers other sizes, also 1560 x 720 drawn with 3120 x 1440 pixels, and the GPU fits those to the panel. What macOS needs for it, all
   seen on the Astro: the entry
   `default-resolution` in a file in `/Library/Displays` (WindowServer takes every panel of 6.5 inches or less in width for one with 72 dots an
   inch, and then chooses no Retina by itself; the entry names the size in points, 1170 x 540), `IOMFBMaxSrcPixels` and `IOMFBScalingLimits`, and for sizes with more pixels than the panel the entries `scale-resolutions` in the same file
   (`image/DisplayProductID-756e6b6e`; for a built-in display of a machine that macOS does not know, it looks for maker 610 and this model, "unkn"). An entry there has 12 bytes. One of 16 bytes is skipped if its last number is above 7, as in the usual
   recipes for Intel Macs. Still open: the pointer
   has no layer of its own, and there is no signal from the panel for the right moment.
5. **Keyboard and touch.** **The keyboard types into the console (2026-12-30):** the EL2 stub reads the AW9523 on i2c8
   (`boot/keyboard.h`). **It types on the desktop, too:** while the desktop is on the panel, the kext asks the stub for the keys that
   are down (`KEYS_CALL`) and is a HID keyboard (`kext/keys.hpp`, `kext/astro_hid.cpp`). Alt is Command and Fn+Alt is Option.
   Fn+B and Fn+N make the panel darker and brighter, and Fn+G changes
   the correction of its greys, which it shows too dark by itself (`boot/screen.h`). Then the GT9897 touchscreen as a pointer,
   once there is something to point at.
6. **More cores.** The four A55s, then the A76s. The cores are numbered in Aff1, which Malum notes Apple's GIC driver does
   not expect. macOS also expects matching cores in a virtual machine, and the two types have different instruction caches.
7. **Wi-Fi.** The radio is inside the MT6873 and macOS has no driver for it, so this is a new driver and a large one.
8. **GPU.** See the [GPU plan](gpu-plan.md).

Starting without Linux comes last. It needs a small first stage in `boot_a` that loads the rest from UFS.

## The installed macOS

**It starts on the Astro (2026-12-30),** from a disk image on the computer at the other end of the USB cable. SSH answers after 38 seconds. After about
two minutes, on the first start, the account is logged in, and Dock, Finder, Control Center and Setup Assistant run, with the GPU and five cores.
Nothing is written to the Astro's own storage.

1. `image/build_image.py` makes the image with Malum's installer (28 GiB, 18 GB used). It takes a few minutes, as system images that are here
   already are not downloaded again.
2. Malum's `malum-bmc/host/pi5_netdisk_server.py IMAGE --overlay DIR` serves it. The changes go to DIR and the image stays as it is. It uses
   192.168.77.1, which the computer's end of the cable needs as a second address.
3. `boot/pack.py --machine astro --cores 0,4,5,6,7 --installed IMAGE --program build/metal/MalumMaliMetal` makes the kernel's image, and
   `boot/stage2.sh` starts it, without a RAM disk.

Once, for Retina by default and the size of 1560 x 720: copy `image/DisplayProductID-756e6b6e` to
`/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-610/` on the installed macOS, and restart it.

The disk is Malum's network disk driver as it is, on our own Ethernet rings (`kext/astro_net.cpp`).

**Pictures that failed.** For the first hours every picture with Core Animation's glass in it failed, macOS drew the whole screen again and
again, and nothing said why. The glass kernel has 1024 threads in a group and the G57 has room for 512 (`docs/gpu-plan.md`). The plug-in
now says in macOS's log why something is not drawn: `log show --predicate 'eventMessage CONTAINS "astro:gpu"'`.

Still open: what macOS does when the cable is out for a moment, the clock (macOS is some minutes behind and has no time server), and
`screencapture`, which makes no picture.

## Recovery

**Its screen appears on the Astro (2026-12-30)**, with the GPU driver and the Metal plug-in (`gpu/metal/pack_recovery.sh`). Without them the
window server aborts about 33 seconds after each start, and no picture reaches the display driver.

What stood in the way, after the plug-in was built:

- **The plug-in was gone when it was needed.** Recovery's start script unmounts every RAM disk (`umount -f -v -A -t tmpfs`) and then mounts its
  data volume. The plug-in can only be put in place after that.
- **The panel driver refused every picture.** WindowServer's have 16-bit floating-point colours (`RGhA`, 8 bytes a pixel), and Malum's
  framebuffer service takes only `BGRA`, without a message. The driver now converts them (`kext/half_colour.hpp`) and says why it refuses one.

Still open:

- **Heat.** macOS does not know the Astro's temperatures and never slows the cores down. So `stage2.sh` gives the fast ones 1.55 GHz and not 2.0.
- **`mobileactivationd` crashes** again and again, and `ReportCrash` uses a core for each time. Malum's `docs/DAEMON-DIET.md` has one reason: the
  kernel's BootPolicy service waits for NVRAM. With Malum's NVRAM controller (in memory only) BootPolicy is there, but the daemon still stops, at
  another place (offset `0x5a2f4`; without BootPolicy, Malum saw `0x5a404`). BootPolicy misses the local policy that iBoot gives a Mac. Seen in
  Recovery; an installed macOS may differ.
- **Touch** works as a mouse with one button (`kext/astro_touch.cpp`, `astro_touch=1`): a finger pressed Recovery's Continue. No right button and no scrolling yet.
- **An endless loop, seen in one boot.** A program ran one instruction again and again, because Malum's code could not read its page (access flag
  clear, `insn=0xdead000b`). The likely reason is an old entry in the TLB, and the EL2 stub now removes it. It did not come back, so
  that code has never run and **is not proven**.

What the boot needed: the volume for the hardware's settings (`boot/make_isc.py`), `root-matching` and `boot-uuid` in the
device tree, and `fips_mode=0x40`. It waits about a minute for two volumes that are not there. launchd writes a lot to the
console, which slows down everything on one core.

**A shell while it runs:** a job started from the single-user shell before `exit` can call the computer over the network with
bash's `/dev/tcp` and run what it gets. `sample` works on the window server there, but needs a minute or more.

## More cores, and their speed

macOS gets core 0 and the four fast ones, 4 to 7 (`pack.py --cores 0,4,5,6,7`; the default is still one core). All eight work in QEMU; on the Astro
only these five have run.

| Recovery on the Astro | desktop session starts in | pictures in 10 s |
|---|---|---|
| one core at the speed that Linux happened to use, 0.5 to 2.0 GHz | 92 s | up to 18 |
| one core at 2.0 GHz (`stage2.sh`) | 23 s | 38 |
| five cores | 10 s | 38 |
| five cores, with a wake-up that was missing in our display driver | 7 s | 363 to 393 |

- **Numbers:** the Astro's cores have theirs in the second byte of MPIDR. Apple's kernel copes with that, also for interrupts between cores,
  but for one instruction where a core starts (`patch_core_number`).
- **Start:** a core starts with its caches off. What it reads first has to be cleaned from the first core's caches (`clean_for_start`, after Malum).
- **The EL2 stub** has a stack for each core, and a lock that needs no atomics, because its memory is uncached.

## Lessons about the hardware

- **EP0 of the MTU3:** `TXPKTRDY` reads 0 right after it is written. `FIFOFULL` shows if the computer has taken the packet.
  Setting `DATAEND` before that loses the packet, and the computer waits five seconds. Linux waits for an interrupt instead.
- **I2C clocks:** `i2c_sel`, `infra_i2c0` and the gate of the bus itself have to come on in that order. Linux switches all three
  off between transfers. An access to the inner ones without the outer ones blocks the core, and the bus needs a reset.
- **A bus reset** may only clear the address in `DEVICE_CONF`. The rest of the register belongs to the speed negotiation.
- **pstore after a reset:** LK saves the log to `expdb` after a watchdog timeout. After any other reset it restores the last
  saved one, so Debian shows an old log. The EL2 stub therefore resets the board by a timeout of a second.

## Risks

| Risk | Why it matters | Found in stage |
|---|---|---|
| No ITS | No problem in QEMU | 1, passed |
| 13 MHz timer | Malum changed the Pi's to 24 MHz because some macOS deadlines assume it. QEMU reaches a shell at 62.5 MHz, so a shell should work; the desktop may misbehave. The Astro's rate may not be changeable. The shell works at 13 MHz in QEMU | 1, passed; later for the desktop |
| Vendor PSCI cannot take cores offline | kexec refuses to run | 2 |
| A TLB erratum of the Cortex-A55 or A76 | Linux reports "Broken broadcast TLBI completion" on the Astro and repeats those instructions. Apple's kernel does not | with more cores |
| Devices still writing to memory after kexec | Random corruption. Use a minimal Linux with display, Wi-Fi and video modules not loaded | 2, 3 |
| Vendor TF-A resets on an unexpected access | One RK3588 vendor TF-A does, without a message | 3 |
| 4 GiB for macOS | Tight for a desktop | later |
