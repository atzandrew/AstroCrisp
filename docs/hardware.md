# Hardware facts for the boot code

"Log" is an Astro boot log of mainline 6.18.58 from 2026-11-25. "DTS" is mainline's `mt8192.dtsi`, which the MT6873
port uses. "Notes" are the documents in astro-linux618.

## CPU, interrupts, timer

| Fact | Value | Source |
|---|---|---|
| Boot core | CPU 0, Cortex-A55 r2p0, MPIDR 0 | log |
| Cores | 0-3 Cortex-A55, 4-7 Cortex-A76 r4p0; MPIDR `0x000` to `0x700` (numbered in Aff1) | log |
| Exception level | All eight cores start at **EL2** | log, and the vendor kernel's log |
| VHE | Present, and Linux uses it | log |
| PAC | None | Cortex-A55 and A76 are ARMv8.2 |
| LSE atomics, LDAPR | Present | log |
| 16 KiB pages | Supported on the A55 (`ID_AA64MMFR0_EL1` = `0x101122`) | stage 2 log; the A76 not read |
| GIC | GICv3, `GICD_CTLR.DS=0` (security on, as on RK3588) | log |
| GICD | `0x0c000000`, size `0x40000` | DTS |
| GICR | `0x0c040000`, `0x20000` per core | DTS, log |
| ITS | None described | DTS |
| Timer | **13 MHz**, virtual timer on PPI 11 (INTID 27) | log, DTS |
| PSCI | 1.1, through SMC. SYSTEM_OFF does not work properly on the vendor firmware | log, notes |

## Devices

| Device | Address | Note |
|---|---|---|
| Watchdog (TOPRGU) | `0x10007000` | 31 s at most. Resetting the board this way has been observed |
| UART0 | `0x11002000` | **No pads known on the board** |
| Keyboard | AW9523 at `0x5b` on i2c8 | The AP's I2C channel is at base + `0x100` |
| GPU | Mali-G57 at `0x13000000` | |
| Private interrupts | 16-21, 24 and 31 are always asserted, all level-triggered | stage 2 log |
| USB | MTU3 at `0x11201000` with an xHCI host at `0x11200000` | Linux: `mtu3`, `xhci-mtk`, USB 3 root hub |
| Display | SH8802B AMOLED, 1080x2340, DSI **command mode** | Pixels written to memory do not appear until a frame is sent. Path: OVL0, OVL0_2L, RDMA0, ..., DSI0 (`boot/screen.h`) |

## Memory

8 GiB from `0x40000000` to `0x23fffffff`. The parts that matter (from the log):

| Range | Use |
|---|---|
| `0x40000000`-`0x4cdfffff` | Free. LK puts a kernel at `0x40080000` and reserves 124 MiB for it |
| `0x4ce00000`-`0x4cffffff` | TF-A. Never touch |
| `0x4d000000`-`0x4d00ffff` | MediaTek RAM console |
| `0x4d010000`-`0x4d0effff` | pstore. Survives a watchdog reset; the console zone is at `0x4d09f000`, `0x40000` long |
| `0x70000000` | Console framebuffer of the Astro's initramfs |
| `0x78000000`-`0x7dd7ffff` | Free |
| `0x7dd80000`-`0x7fafffff` | LK's framebuffer |
| `0x7fb00000`-`0xbfffffff` | Many holes: MCUPM, SSPM, modem |
| `0xc0000000`-`0xfd86ffff` | Free. Linux's CMA area is in it, from `0xe9800000` |
| `0xfd870000`-`0xffffffff` | Holes: TEE and others |
| `0x100000000`-`0x13fffefff` | Free |
| `0x13ffff000`-`0x13fffffff` | Reserved by the DRAM controller |
| `0x140000000`-`0x23fffdfff` | Free: the largest block without a hole |
| `0x23fffe000`-`0x23fffffff` | Reserved by the DRAM controller |

## Boot chain

- `boot_a` is **40 MiB**. Malum's packed RK3588 image is 78 MiB before a RAM disk is added.
- The Astro's running kernel has `CONFIG_KEXEC=y` and `CONFIG_KEXEC_FILE=y` (read on the device, 2026-12-30). kexec works (stage 2).
- Mainline's `mtk_wdt` is stopped on reboot, so after a kexec **the watchdog is off** until something starts it.
