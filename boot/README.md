# Boot code

Makes one file with the header of an arm64 Linux `Image`, for kexec. It holds a loader, a small EL2 stub, macOS's
translated kernel, its device tree and Apple's RAM disk.

**On the Astro, macOS runs commands in its shell** ([log and history](../docs/first-boot-plan.md)). The macOS image contains Apple's files, so it must not be shared.

| File | What it does |
|---|---|
| `start.S`, `loader.c` | Turns VHE off, starts the watchdog and the log, copies the parts into place |
| `el2.c` | Stays at EL2: answers the kernel's hypervisor calls, keeps the log, types the script, feeds the watchdog |
| `usb.h`, `usb_test.c` | The console as a USB serial port, on the MTU3 controller in device mode; its test on the computer against a model |
| `console.py`, `70-astrocrisp.rules` | For the computer at the other end of the cable: a terminal for the shell, or `--reset`; and its udev rule |
| `log.h` | The log in pstore's console zone, and the watchdog registers |
| `pack.py` | Apple's device tree and boot arguments for the Astro, the kernel patches, the image |
| `run_qemu.py`, `fake_kexec.S` | Runs the QEMU image on a machine like the Astro, entered as from kexec |
| `probe_start.S`, `probe.c` | Stage 2: a test program in macOS's place, without Apple files (`pack.py --probe`) |
| `kexec_load.py`, `stage2.sh` | For the Astro, as root: load an image, and run stage 2 |

It uses an unchanged checkout of [ProjectMalum](https://github.com/Cam396/ProjectMalum) at `add7cab`, next to this
repo or in `$MALUM`. The files that started as copies of Malum's say so (MIT, `LICENSE.malum`).

```sh
cd ../ProjectMalum     # with aarch64-linux-gnu-gcc and python3
python3 core/kernel/extract_ipsw.py UniversalMac_27.2.1_26B131_Restore.ipsw --ramdisk
python3 core/kernel/malum_xlate.py
python3 core/kernel/inject_el1_shim.py
cd ../AstroCrisp/boot
python3 pack.py --machine qemu && python3 run_qemu.py     # about 10 s; the log is build/boot/qemu.log
python3 pack.py --machine astro
```

`pack.py --script 'ls /bin'` gives the shell other commands, one `--script` for each line. When a run fails,
`run_qemu.py` shows the physical address of a panic, or where the core is when the output stops. `--trace 'arm_gt_*'`
adds QEMU's own events to the `.errors` file.

## What is changed in the kernel

On top of Malum's translation and EL1 shim, `pack.py` changes these places. Each is checked first, so another kernel
is refused.

- **Serial port:** the five functions become `hvc` calls to the EL2 stub.
- **Timer:** Malum's RK3588 patch, unchanged. With the GIC's security on, the timer arrives as an IRQ and not as an FIQ.
- **Private interrupts:** only the timer's is turned on. Eight others are always asserted on the Astro.
- **Two fixed addresses of Apple's hypervisor**, `0x400000` and `0x4ffff8`, move to a page of RAM. On Malum's boards
  they are RAM already. The Astro has none there, so the access could hang the bus.
