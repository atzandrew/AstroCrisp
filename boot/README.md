# Boot code

Makes one file with the header of an arm64 Linux `Image`, for kexec. It holds a loader, a small EL2 stub, macOS's
translated kernel and its device tree. The RAM disk with Apple's system is a second file, which kexec puts straight into its place.

**On the Astro, macOS runs commands in its shell** ([log and history](../docs/first-boot-plan.md)). Both files contain Apple's, so they must not be shared.

| File | What it does |
|---|---|
| `start.S`, `loader.c` | Turns VHE off, starts the watchdog and the log, copies the parts into place |
| `el2.c` | Stays at EL2: answers the kernel's hypervisor calls, keeps the log, types the script, feeds the watchdog |
| `usb.h`, `usb_test.c` | The console as a USB serial port and macOS's network as a USB Ethernet adapter (CDC ECM), on the MTU3 controller in device mode; its test on the computer against a model |
| `net.h`, `net_test.h` | The frames between macOS's driver (`../kext`) and the EL2 stub; for QEMU, a computer at the other end that answers and sends pings |
| `keyboard.h`, `keyboard_test.c` | The Astro's keyboard as input for the console, with Planet's US layout; Fn+Tab is Escape. Its test on the computer against a model |
| `screen.h`, `font.h`, `screen_test.c` | The console as text on the panel, one whole picture at a time; the font is Spleen (BSD-2-Clause, in the file); its test on the computer |
| `tables.h` | The EL2 stub's page tables: only the console's picture is memory that takes writes together |
| `picture.h` | How macOS's display driver (`../kext`) hands its pictures to `screen.h` |
| `console.py`, `70-astrocrisp.rules` | For the computer at the other end of the cable: a terminal for the shell, or `--reset`; and its udev rule |
| `log.h` | The log in pstore's console zone, and the watchdog registers |
| `cores.S` | The way in for every core but the first |
| `pack.py` | Apple's device tree and boot arguments for the Astro, the kernel patches, the image |
| `run_qemu.py`, `fake_kexec.S` | Runs the QEMU image on a machine like the Astro, entered as from kexec |
| `probe_start.S`, `probe.c` | Stage 2: a test program in macOS's place, without Apple files (`pack.py --probe`) |
| `make_isc.py` | A small container that Recovery needs, made by Apple's own program in QEMU |
| `kexec_load.py`, `stage2.sh` | For the Astro, as root: load an image and its RAM disk, and start them |

It uses an unchanged checkout of [ProjectMalum](https://github.com/Cam396/ProjectMalum) at `add7cab`, next to this
repo or in `$MALUM`. The files that started as copies of Malum's say so (MIT, `LICENSE.malum`).

```sh
cd ../ProjectMalum     # with aarch64-linux-gnu-gcc and python3
python3 core/kernel/extract_ipsw.py UniversalMac_27.2.1_26B131_Restore.ipsw --ramdisk
python3 core/kernel/malum_xlate.py
python3 core/kernel/inject_el1_shim.py
mkdir -p ../AstroCrisp/build/recovery                     # with 7-Zip; the GPT image is from the first command
7z x -so -tGPT build/work/ramdisk_gpt.raw 0.ramdisk.apfs > ../AstroCrisp/build/recovery/restore.apfs
cd ../AstroCrisp/boot
python3 ../kext/build.py                                  # with clang, lld and llvm
python3 pack.py --machine qemu && python3 run_qemu.py     # about 10 s; the log is build/boot/qemu.log
python3 pack.py --machine astro                           # build/boot/astrocrisp-astro.img and restore.disk
```

On the Astro, next to `kexec_load.py`: `stage2.sh astrocrisp-astro.img restore.disk`.

`pack.py --script 'ls /bin'` gives the shell other commands, one `--script` for each line. When a run fails,
`run_qemu.py` shows the physical address of a panic, or where the core is when the output stops. `--trace 'arm_gt_*'`
adds QEMU's own events to the `.errors` file. `build/boot/qemu.png` is what the panel would show.

`run_qemu.py --storage FILE` gives macOS a UFS disk; writing to it and starting from it: [the storage plan](../docs/storage-plan.md).

## Recovery

`pack.py --recovery` takes the system of macOS's Recovery instead: 1.9 GB, with the real window server. It needs two files:

```sh
7z e -tdmg 022-22150-178.dmg 4.apfs -obuild/recovery      # from the IPSW, decrypted
python3 boot/make_isc.py                                  # build/recovery/isc.apfs
python3 boot/pack.py --machine astro --recovery --multi-user --extra-args 'bs_data_size=1024 fips_mode=0x40' --feed-seconds 900
```

`fips_mode=0x40` leaves out one of the crypto library's self-tests, the hash over its own code, as Malum's translation changes
that code. The other tests run. `bs_data_size` is the size in MB of the writable part, in RAM. [What happens
then](../docs/first-boot-plan.md#recovery). For its screen it needs the GPU and the Metal plug-in: `../gpu/metal/pack_recovery.sh`.

## Network

The Astro is `10.73.0.2`, and the computer needs `10.73.0.1/24` on the adapter that appears (MAC `02:41:43:00:00:01`):

```sh
nmcli con add type ethernet con-name AstroCrisp ethernet.mac-address 02:41:43:00:00:01 \
    ipv4.method manual ipv4.addresses 10.73.0.1/24 ipv4.never-default yes
```

The RAM disk has no network programs, but its bash can do TCP: `cat </dev/tcp/10.73.0.1/7000`. Measured on the Astro: 8 MB in
3.7 s. `pack.py --usb-cycles 30` makes a test image that leaves the cable and comes back 30 times, and logs a trace of the
controller's events when a transfer gets stuck.

## Screen

Linux has to leave the panel on. Build `../linux/keep_display.c` against the Astro's kernel (`make -C KERNEL O=OBJECTS M=...
modules`) and put `keep_display.ko` next to `stage2.sh`, which loads it right before kexec. Without it there is only the
serial console. The picture goes black after 60 seconds without anything new, as the panel is an OLED. A key lights it again.

When a macOS program draws, its pictures replace the text. The text comes back when the program ends, at a panic and at a reset.

## What is changed in the kernel

On top of Malum's translation and EL1 shim, `pack.py` changes these places. Each is checked first, so another kernel
is refused.

- **Serial port:** the five functions become `hvc` calls to the EL2 stub.
- **Timer:** Malum's RK3588 patch, unchanged. With the GIC's security on, the timer arrives as an IRQ and not as an FIQ.
- **Private interrupts:** only the timer's is turned on. Eight others are always asserted on the Astro.
- **Two fixed addresses of Apple's hypervisor**, `0x400000` and `0x4ffff8`, move to a page of RAM. On Malum's boards
  they are RAM already. The Astro has none there, so the access could hang the bus.
