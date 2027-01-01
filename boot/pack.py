#!/usr/bin/env python3
"""Makes the boot image: one file, with the header of an arm64 Linux Image, that has the loader and everything it copies.

Uses an unchanged checkout of ProjectMalum (commit MALUM) next to this repo, or in $MALUM, after its extract_ipsw.py,
malum_xlate.py and inject_el1_shim.py. The image has Apple's files in it, so it must not be given to others.

--machine astro is for the device, --machine qemu for run_qemu.py. The two differ only in struct Machine.
"""
from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
import uuid
import time
from dataclasses import dataclass, replace
from pathlib import Path

HERE = Path(__file__).resolve().parent
MALUM = Path(os.environ.get("MALUM", HERE.parents[1] / "ProjectMalum")).resolve()
MALUM_COMMIT = "add7cab1eb56b1d8dc82a5f5c1520ac754e51ad7"
CHIP = MALUM / "drivers/experimental/rk3588/boot"
sys.path[:0] = [str(CHIP), str(MALUM / "core/kernel")]
from appledt import DeviceTree  # noqa: E402
from nvram import NVRAMBootSpec, empty_bank  # noqa: E402
import rk3588_console  # noqa: E402  (where the serial port functions are, and their hash)
import rk3588_timer_irq  # noqa: E402  (nothing in it is about the RK3588: any GICv3 with security on)
from rk3588_pack import CFLAGS, trustcache  # noqa: E402
from rk3588_boot_data import KERNEL_ENTRY_VA, NOT_THERE, PREBOOT_UUID  # noqa: E402

KC_VA = 0xFFFF_FE00_0700_4000  # where the kernel collection is linked
EL2_PA, EL2_BYTES = 0x7800_0000, 0x3_0000
FDT_PA, FDT_BYTES = 0x7820_0000, 0x10_0000
RECOVERY_UUID = b"F8F791DE-D5B6-45E2-8E34-CA058F274722\0"  # of the volume in 022-22150-178.dmg
INSTALLED = ("141-12228-174.dmg.aea", "141-12293-176.dmg.aea", "141-12233-179.dmg")  # the system and its two cryptexes
LOG_PA, LOG_BYTES = 0x4D09_F000, 0x4_0000
CONFIG_PA, CONFIG_BYTES = 0x7C00_0000, 0x10_0000  # the message address is its last word
# Two devices that are only pages of RAM: the serial port, which the patched kernel maps and never touches, and a PL031
# clock, whose seconds the EL2 stub counts. Without a clock the kernel waits a minute for one, longer than the watchdog.
UART_PA, CLOCK_PA, RAM_DEVICES = CONFIG_PA + 0x1_0000, CONFIG_PA + 0x2_0000, (CONFIG_PA + 0x1_0000, 0x2_0000)
NET_PA, NET_BYTES = CONFIG_PA + 0x4_0000, 0x4_8000  # the rings of net.h, for the driver in kext/
FB_PA, FB_BYTES = 0x7000_0000, 1080 * 2340 * 4  # reserved in Linux, too, and outside of macOS's memory
PICTURES_PA = 0x7100_0000  # what picture.h describes, for the display driver in kext/
# macOS's memory. Between its pieces is what belongs to others, and no processor may touch that, not even ahead of time, so nothing may map
# it: DPM, PICACHU and the TEE from 0xFD87_0000 to 4 GiB, and the page at 0x1_3FFF_F000, which is the DRAM controller's. Its second page, at
# 0x2_3FFF_F000, is behind the end. The kernel maps and frees the pieces before itself by the table of patch_pieces. What is between the
# trust cache and the kernel collection it leaves alone, and from the kernel collection to the end it takes all.
PIECES = ((0xC000_0000, 0xFD87_0000), (0x1_0000_0000, 0x1_3DF0_0000))
PHYS_BASE, MEM_END = PIECES[0][0], 0x2_3FFF_C000
MEM_SIZE = MEM_END - PHYS_BASE
PANIC_BYTES = 0x8_0000  # the last of it: where the kernel writes the text of a panic. Has to count as RAM, but is not for programs
PANIC_PA, FREE_SIZE = MEM_END - PANIC_BYTES, MEM_SIZE - PANIC_BYTES
TC_PA, TC_END = PIECES[-1][1], 0x1_3E00_0000  # the kernel's first own piece: its map before it has to end here
MAIN_PA = 0x1_4000_0000
KC_PA = 0x1_4100_4000
VIRT_BASE = KC_VA - (KC_PA - PHYS_BASE)  # below the kernel's own addresses, but only what is from the trust cache on gets mapped there
DT_PA = 0x1_4620_0000
BA_PA = 0x1_4628_0000
RD_PA = 0x1_4640_0000
ENTRY_PA = KERNEL_ENTRY_VA - VIRT_BASE + PHYS_BASE
assert (PHYS_BASE - VIRT_BASE) % (32 << 20) == 0
assert all(a % 0x4000 == b % 0x4000 == 0 and a < b for a, b in PIECES) and all(a[1] < b[0] for a, b in zip(PIECES, PIECES[1:]))
assert len(PIECES) <= 7  # the kernel has room for 8, and one is from the RAM disk to the end
TIMER_HZ = 13_000_000
CPU_HZ = 2_000_000_000  # only what the kernel says; the core runs as Linux has left it
BOOT_ARGS = "debug=0x14a serial=3 -v -noprogressonce keepsyms=1 -vm_compressor_wk_sw astro_ip=1"
SCRIPT = ("uname -a", "sysctl hw.memsize hw.ncpu", "ls /")
FEED_SECONDS, PROBE_SECONDS = 180, 10
PROBE_BYTES = 16 << 20
CORES_MAX = 8
USB_INTERRUPT = 32 + 96

PLAN, COPY, MOST_COPIES, PLAN_MAGIC = struct.Struct("<IIQQQQ"), struct.Struct("<QQQ"), 8, 0x31525453
LINE, BEHIND = 64, 0x1_0000


@dataclass(frozen=True)
class Machine:
    arm_io: tuple[int, int]
    gicd: tuple[int, int]
    gicr: tuple[int, int]
    watchdog: int
    usb: int | None = None  # MTU3 in device mode, for the console
    usb_cycles: int = 0
    quiet: bool = False
    display: bool = False   # the panel and the keyboard; else the picture is only in memory
    gpu: tuple[int, int, int, int] | None = None  # registers, interrupts
    parts: tuple[tuple[str, int, tuple[int, ...], int], ...] = ()  # others: name, registers, interrupts, 1 for level and 0 for edge
    wlan: tuple[int, int] | None = None  # the same
    ufs_write: tuple[uuid.UUID, ...] = ()  # the unique numbers of the partitions that macOS may write to
    ufs: tuple[int, int, int] | None = None  # the storage: registers, those of its clocks (0: none), interrupt
    core_shift: int = 0  # where a core's number is in MPIDR
    cores: tuple[int, ...] = (0,)  # those that macOS gets; the first one is the one that boots


MACHINES = {
    "astro": Machine((0x0C00_0000, 0x1400_0000), (0x0C00_0000, 0x1_0000), (0x0C04_0000, 0x10_0000), 0x1000_7000, 0x1120_0000, display=True,
                     gpu=(0x1300_0000, 32 + 365, 32 + 364, 32 + 363), wlan=(0x1800_0000, 32 + 376), ufs=(0x1127_0000, 0x1000_1000, 32 + 105), core_shift=8,
                     parts=(("dsi0", 0x1401_0000, (32 + 265,), 1), ("pio", 0x1000_B000, (32 + 212,), 1), ("keypad", 0x1001_0000, (32 + 74,), 0), ("i2c0", 0x11F0_0000, (32 + 112,), 1),
                            ("i2c5", 0x11E0_0000, (32 + 117,), 1), ("i2c8", 0x11D0_1000, (32 + 120,), 1), ("afe", 0x1121_0000, (32 + 202,), 1),
                            ("thermal", 0x1100_B000, (32 + 169, 32 + 170), 1), ("usb-device", 0x1120_1000, (USB_INTERRUPT,), 1))),
    # The watchdog is a page of RAM, which run_qemu.py reads.
    "qemu": Machine((0x0800_0000, 0x3800_0000), (0x0800_0000, 0x1_0000), (0x080A_0000, 0x10_0000), 0x7840_0000, ufs=(0x1000_0000, 0, 32 + 4)),  # the storage only with run_qemu.py --storage
}


class PackError(ValueError):
    pass


PLUGIN = "/System/Library/Extensions/{0}.bundle/Contents/MacOS/{0}"  # {0}: the program's name, AstroG57Metal for the one from gpu/plugin


def run(*command: object) -> str:
    done = subprocess.run([str(c) for c in command], capture_output=True, text=True)
    if done.returncode:
        raise PackError(f"{command[0]} failed:\n{done.stderr}")
    return done.stdout


def tool(name: str) -> str:
    found = shutil.which(f"aarch64-linux-gnu-{name}") or (shutil.which(name) if os.uname().machine == "aarch64" else None)
    if not found:
        raise PackError(f"needs aarch64-linux-gnu-{name}")
    return found


def patch_console(kernel: bytes) -> bytes:
    """The kernel's five serial port functions become calls to the EL2 stub (enum CONSOLE_* in el2.c)."""
    first = rk3588_console.BLOCK_VA - rk3588_console.IMAGE_VA_BASE
    block = kernel[first:first + rk3588_console.BLOCK_LEN]
    if hashlib.sha256(block).hexdigest() != rk3588_console.BLOCK_SHA256:
        raise PackError("the serial port functions are not those of 26B131, or are patched already")
    ret, hvc = 0xD65F03C0, lambda number: 0xD4000002 | number << 5
    out = bytearray(kernel)
    for at, words in ((0x00, (hvc(0xA3), ret)),        # receive a byte
                      (0x14, (hvc(0xA2), ret)),        # is there one
                      (0x2C, (hvc(0xA1), ret)),        # send w0
                      (0x3C, (0x52800020, ret)),       # is there room: mov w0, #1
                      (0x54, (ret,))):                 # set up
        struct.pack_into(f"<{len(words)}I", out, first + at, *words)
    return bytes(out)


def patch_hypervisor_pages(kernel: bytes) -> bytes:
    """AppleVirtualPlatform uses two fixed addresses of Apple's hypervisor: 0x400000, where it describes the virtual
    machine, and 0x4ffff8, where the kernel leaves the address of a message and then looks for a reply. The Astro has no
    RAM there, and an access could hang the bus. On other boards of Malum both are RAM. So here they get RAM, too: a
    description of zeros, and messages that nobody answers."""
    out = bytearray(kernel)
    for va, old, new in ((0xFFFF_FE00_08AB_8254, 0x91500118, 0xB2661118),   # add x24, x8, #0x400000 -> orr x24, x8, #CONFIG_PA
                         (0xFFFF_FE00_08AB_8098, 0x72A009F9, 0x72AF81F9)):  # movk w25, #0x4f, lsl #16 -> #0x7c0f
        at = va - rk3588_console.IMAGE_VA_BASE
        if struct.unpack_from("<I", kernel, at)[0] != old:
            raise PackError(f"the instruction at {va:#x} is not that of 26B131")
        struct.pack_into("<I", out, at, new)
    return bytes(out)


def patch_private_interrupts(kernel: bytes) -> bytes:
    """AppleARMGICv3::initBankedInterface turns on all of a core's private interrupts, 16 to 31. On the Astro 16 to 21, 24
    and 31 are always asserted (probe.c), so the core would never leave the interrupt path. The loop now does only 27, the
    timer, the only one of them that the kernel uses here."""
    out = bytearray(kernel)
    for va, old, new in ((0xFFFF_FE00_07FA_FF64, 0x52800214, 0x52800374),   # mov w20, #16 -> #27
                         (0xFFFF_FE00_07FA_FF94, 0x7100829F, 0x7100729F)):  # cmp w20, #32 -> #28
        at = va - rk3588_console.IMAGE_VA_BASE
        if struct.unpack_from("<I", kernel, at)[0] != old:
            raise PackError(f"the instruction at {va:#x} is not that of 26B131")
        struct.pack_into("<I", out, at, new)
    return bytes(out)


def patch_core_number(kernel: bytes) -> bytes:
    """Where a core starts, the kernel looks for its data by the lowest byte of MPIDR. The Astro's cores have their numbers in the next
    byte. Everywhere else the kernel uses both bytes, also for the GIC, so this does it, too."""
    at, old, new = 0xFFFF_FE00_09ED_0414 - rk3588_console.IMAGE_VA_BASE, 0x92401DE0, 0x92403DE0  # and x0, x15, #0xff -> #0xffff
    if struct.unpack_from("<I", kernel, at)[0] != old:
        raise PackError("the code where a core starts is not that of 26B131")
    return kernel[:at] + struct.pack("<I", new) + kernel[at + 4:]


def patch_first_table(kernel: bytes) -> bytes:
    """arm_vm_init makes a table for each 64 GB from virtBase to the end of what the kernel maps where it is linked, but it counts them from
    virtBase itself. Here that is in the 64 GB before the kernel's, which then would get none. So the count starts with the kernel's 64 GB:
    nothing before them gets mapped that way, and the map of all memory, which is there, makes its table by itself, as always."""
    at, old, new = 0xFFFF_FE00_0A09_FDF0 - rk3588_console.IMAGE_VA_BASE, 0xF9428513, 0xB2575BF3  # ldr x19, [gVirtBase] -> mov x19, #VM_MIN_KERNEL_ADDRESS
    if struct.unpack_from("<I", kernel, at)[0] != old:
        raise PackError("the code that makes the kernel's first page tables is not that of 26B131")
    return kernel[:at] + struct.pack("<I", new) + kernel[at + 4:]


# Of 26B131: the kernel's own functions that pieces.S calls, with the SHA-256 of their first bytes; the two calls; and unused zeros
# between the end of __TEXT_EXEC's last section and the end of the segment
PIECES_CALLS = {"arm_vm_physmap_slide": (0xFFFF_FE00_0A0A_25E0, 0x160, "c30740c5066a87fea39998e6d9ffab9e019814116804993ce17836f7a2bd2d2f"), "phystokv": (0xFFFF_FE00_0A09_E740, 0x40, "739a2204eb0a9a6f356b5b79c37067febd880022fa607832e4ef25668c4ab8e0"),
                "ml_static_mfree": (0xFFFF_FE00_0A0A_B95C, 0x1C4, "f3fcabae833f534ab259f7783ce5733819393e1489c6d58df970ba8990c1d6a7")}
PIECES_SITES = (("map_pieces", 0xFFFF_FE00_0A0A_0EA8, 0x20, 0x1C, "ca5bb7436becdf01fd919a9e63bb044c6192185ad5ef9b77113dd14825fbdcab"), ("free_pieces", 0xFFFF_FE00_0A09_F9A8, 0x24, 0x20, "fbb8726a2fc121cfd181cc130e1e592ee18de8b859308d14a427dd447958c6ac"))
PIECES_ROOM = (0xFFFF_FE00_0A85_6F2C, 0xFFFF_FE00_0A85_8000)
PIECES_VA = 0xFFFF_FE00_0A85_7000


def patch_pieces(kernel: bytes, work: Path) -> bytes:
    """The kernel's two calls that take all memory before itself as one piece go to pieces.S, which does the same for each of PIECES"""
    at = lambda va: va - rk3588_console.IMAGE_VA_BASE
    if any(kernel[at(PIECES_ROOM[0]):at(PIECES_ROOM[1])]):
        raise PackError("the room for pieces.S in the kernel is not empty: this is not 26B131, or it is patched already")
    for name, va, size, sha in (*((n, *c) for n, c in PIECES_CALLS.items()), *((n, va, size, sha) for n, va, size, _, sha in PIECES_SITES)):
        if (found := hashlib.sha256(kernel[at(va):at(va) + size]).hexdigest()) != sha:
            raise PackError(f"the code for {name} at {va:#x} is not that of 26B131 ({found})")
    elf, binary = work / "pieces.elf", work / "pieces.bin"
    run(tool("gcc"), "-nostdlib", "-static", "-Wl,--build-id=none", f"-Wl,-Ttext={PIECES_VA:#x}", f"-DPHYS_BASE={PHYS_BASE:#x}",
        "-DPIECES=" + ",".join(f"{a:#x},{b - a:#x}" for a, b in PIECES), "-Wl,-e,map_pieces",
        *(f"-Wl,--defsym={n}={c[0]:#x}" for n, c in PIECES_CALLS.items()), HERE / "pieces.S", "-o", elf)
    run(tool("objcopy"), "-O", "binary", "-j", ".text", elf, binary)
    symbols = {f[2]: int(f[0], 16) for f in (line.split() for line in run(tool("nm"), elf).splitlines()) if len(f) == 3}
    code, out = binary.read_bytes(), bytearray(kernel)
    if PIECES_VA + len(code) > PIECES_ROOM[1] or symbols["map_pieces"] != PIECES_VA:
        raise PackError("pieces.S does not fit where it goes")
    out[at(PIECES_VA):at(PIECES_VA) + len(code)] = code
    for name, va, _, call, _ in PIECES_SITES:
        struct.pack_into("<I", out, at(va + call), 0x9400_0000 | (symbols[name] - va - call) >> 2 & 0x3FF_FFFF)
    return bytes(out)


def remove(dt: DeviceTree, path: str) -> None:
    parent = path.rsplit("/", 1)[0]
    if path in dt.children.get(parent, []):
        dt.children[parent].remove(path)
        dt.nodes.pop(path, None)
        dt.children.pop(path, None)


def description() -> bytes:
    """The RAM at CONFIG_PA: zeros, but for the clock"""
    page = bytearray(CONFIG_BYTES)
    clock = CLOCK_PA - CONFIG_PA
    struct.pack_into("<I", page, clock, int(time.time()))  # until the EL2 stub can ask the PMIC: when the image was made
    struct.pack_into("<I", page, clock + 0x0C, 1)  # on
    struct.pack_into("<8I", page, clock + 0xFE0, 0x31, 0x10, 0x04, 0x00, 0x0D, 0xF0, 0x05, 0xB1)  # its identity
    return bytes(page)


def device_tree(stock: bytes, machine: Machine, trust_bytes: int, ramdisk_bytes: int, system_root: bytes | None, no_vm: bool = False) -> bytes:
    """Apple's tree of its virtual machine, changed to the Astro. After Malum's rk3588_boot_data.py."""
    dt = DeviceTree(stock)
    dt.resolve_placeholders()
    chosen, product, io = ("/device-tree/" + n for n in ("chosen", "product", "arm-io"))
    dt.set_u32("/device-tree", "clock-frequency", TIMER_HZ)
    dt.set("/device-tree", "platform-name", b"vma2macos\0")
    dt.put_u64(chosen, "dram-base", PHYS_BASE)
    dt.put_u64(chosen, "dram-size", MEM_SIZE)
    dt.put(chosen, "dram-type", b"LPDDR4X\0")
    dt.put(chosen, "random-seed", os.urandom(256))
    dt.put(chosen, "protected-data-access", bytes(4))
    dt.put(chosen, "sepfw-load-at-boot", bytes(4))
    for node, name in (("defaults", "has-xart"), ("defaults", "force-sep-nonce"), ("filesystems-props", "isc_size")):
        dt.nodes.get(f"/device-tree/{node}", {}).pop(name, None)
    dt.put("/device-tree/defaults", "sleep-disabled", struct.pack("<I", 1))  # nothing could wake the board. Its display still sleeps
    if no_vm:
        dt.put("/device-tree/defaults", "vmm-present", struct.pack("<I", 0))
    bank = 0x4000
    variables = empty_bank(NVRAMBootSpec(format="chrp-v2", bank_size=bank, bank_count=1, common_end=0x2000))
    dt.put(chosen, "nvram-proxy-data", variables)
    dt.put(chosen, "malum-nvram-bank", variables)  # for Malum's nvram_controller.cpp: macOS removes the other one
    for name, value in (("nvram-bank-size", bank), ("nvram-bank-count", 1), ("nvram-current-bank", 0), ("nvram-total-size", bank)):
        dt.put(chosen, name, struct.pack("<I", value))
    dt.set("/device-tree/memory", "reg", struct.pack("<QQ", PHYS_BASE, FREE_SIZE))
    dt.set("/device-tree/pram", "reg", struct.pack("<QQ", PANIC_PA, PANIC_BYTES))  # without both, the kernel's panic ends in more panics
    dt.set(chosen, "embedded-panic-log-size", struct.pack("<I", PANIC_BYTES))
    dt.put(f"{chosen}/memory-map", "TrustCache", struct.pack("<QQ", TC_PA, trust_bytes))
    if ramdisk_bytes:
        dt.put(chosen, "boot-ramdmg-size", struct.pack("<Q", ramdisk_bytes))
        dt.put(chosen, "boot-ramdmg-extents", struct.pack("<QQ", RD_PA, ramdisk_bytes))
        dt.put(chosen, "apfs-preboot-uuid", PREBOOT_UUID)
    if system_root:  # comes before rd=, as Recovery's second container can get the number disk1
        dt.put(chosen, "root-matching", b"<dict><key>IOProviderClass</key><string>AppleAPFSVolume</string><key>IOPropertyMatch</key>"
                                        b"<dict><key>Role</key><array><string>System</string></array></dict></dict>\0")
        dt.put(chosen, "boot-uuid", system_root)  # Apple's boot loader gives it; /usr/libexec/prebootensurer stops without
    dt.set(product, "product-name", b"Astro Slide 5G\0")
    dt.set(product, "product-description", b"Astro Slide 5G running AstroCrisp\0")
    dt.put(product, "product-soc-name", b"MediaTek MT6873\0")
    for path in list(dt.children["/device-tree/cpus"]):
        n = int(path.removeprefix("/device-tree/cpus/cpu"))
        if n >= len(machine.cores):
            remove(dt, path)
            continue
        dt.set(path, "reg", struct.pack("<I", machine.cores[n] << machine.core_shift))
        dt.set(path, "cpu-id", struct.pack("<I", n))
        dt.set(path, "state", b"waiting\0" if n else b"running\0")
        for name, hz in (("timebase-frequency", TIMER_HZ), ("fixed-frequency", TIMER_HZ), ("clock-frequency", CPU_HZ)):
            dt.set(path, name, struct.pack("<Q", hz))
    base = machine.arm_io[0]
    ram = machine.arm_io[1]  # where the pages of RAM are, as arm-io counts: behind the real devices
    dt.set(io, "ranges", struct.pack("<6Q", 0, *machine.arm_io, ram, *RAM_DEVICES))
    for name, at in (("uart0", UART_PA), ("pl031-rtc", CLOCK_PA)):
        dt.set(f"{io}/{name}", "reg", struct.pack("<QQ", ram + at - RAM_DEVICES[0], 0x1000))
        dt.nodes[f"{io}/{name}"].pop("interrupts", None)
    dt.set(f"{io}/gic", "reg", b"".join(struct.pack("<QQ", at - base, size) for at, size in (machine.gicd, machine.gicr)))
    for name in NOT_THERE:
        if name != "pl031-rtc":
            remove(dt, f"{io}/{name}")
    remove(dt, "/device-tree/port-virtual-1")
    dt.nodes[io].pop("soc-generation", None)  # Apple's name for a family of its chips: this is none. With one, macOS says that it can compress pictures as Apple's GPUs do
    dt.set(product, "artwork-display-gamut", b"sRGB\0")  # the panel gets 8 bits a colour, and nobody has measured more; "P3" is that of Apple's virtual machine
    remove(dt, "/device-tree/product/util")  # storage of Apple's virtual machines; with it, DumpPanic waits for a disk service that nobody has, and crashes
    # Apple's display library counts these nodes, and looks for as many displays. kext/astro_display.cpp makes the one.
    display = f"{io}/disp0"
    dt.children.setdefault(io, []).append(display)
    dt.children[display], dt.nodes[display] = [], {}
    dt.put(display, "name", b"disp0\0")
    dt.put(display, "device_type", b"display-subsystem\0")
    if machine.gpu:  # for its interrupts: jobs, address spaces, the rest. All are level high
        gpu = f"{io}/mali"
        dt.children[io].append(gpu)
        dt.children[gpu], dt.nodes[gpu] = [], {}
        dt.put(gpu, "name", b"mali\0")
        dt.put(gpu, "reg", struct.pack("<QQ", machine.gpu[0] - base, 0x4000))
        dt.put(gpu, "interrupt-parent", dt.nodes[f"{io}/gic"]["AAPL,phandle"].value)
        dt.put(gpu, "interrupts", b"".join(struct.pack("<II", n, 1) for n in machine.gpu[1:]))
    for name, at, interrupts, level in machine.parts:
        part = f"{io}/{name}"
        dt.children[io].append(part)
        dt.children[part], dt.nodes[part] = [], {}
        dt.put(part, "name", name.encode() + b"\0")
        dt.put(part, "reg", struct.pack("<QQ", at - base, 0x1000))
        dt.put(part, "interrupt-parent", dt.nodes[f"{io}/gic"]["AAPL,phandle"].value)
        dt.put(part, "interrupts", b"".join(struct.pack("<II", n, level) for n in interrupts))
    if machine.wlan:
        wlan = f"{io}/connac"
        dt.children[io].append(wlan)
        dt.children[wlan], dt.nodes[wlan] = [], {}
        dt.put(wlan, "name", b"connac\0")
        dt.put(wlan, "reg", struct.pack("<QQ", machine.wlan[0] - base, 0x10_0000))
        dt.put(wlan, "interrupt-parent", dt.nodes[f"{io}/gic"]["AAPL,phandle"].value)
        dt.put(wlan, "interrupts", struct.pack("<II", machine.wlan[1], 1))
    if machine.ufs:  # level high
        ufs = f"{io}/ufs"
        dt.children[io].append(ufs)
        dt.children[ufs], dt.nodes[ufs] = [], {}
        dt.put(ufs, "name", b"ufs\0")
        dt.put(ufs, "reg", struct.pack("<QQ", machine.ufs[0] - base, 0x4000))
        dt.put(ufs, "registers", struct.pack("<QQ", *machine.ufs[:2]))  # for kext/astro_ufs.cpp
        dt.put(ufs, "interrupt-parent", dt.nodes[f"{io}/gic"]["AAPL,phandle"].value)
        dt.put(ufs, "interrupts", struct.pack("<II", machine.ufs[2], 1))
        if machine.ufs_write:
            dt.put(ufs, "macos-partitions", b"".join(u.bytes_le for u in machine.ufs_write))
    return dt.serialize()


def boot_args(tree_bytes: int, ramdisk_bytes: int, extra: str, shell: bool) -> bytes:
    """struct boot_args, revision 2, version 2 (xnu, pexpert/pexpert/arm64/boot.h)"""
    text = " ".join(p for p in (BOOT_ARGS, extra.strip(), "rd=disk1s1" if ramdisk_bytes else "", "-s" if shell else "") if p).encode()
    if len(text) > 1023:
        raise PackError(f"{len(text)} bytes of boot-args; there is room for 1023")
    free = (RD_PA + ramdisk_bytes + 0x3F_FFFF) & ~0x3F_FFFF
    args = bytearray(0x1000)
    struct.pack_into("<HH", args, 0, 2, 2)
    struct.pack_into("<QQQQ", args, 8, VIRT_BASE, PHYS_BASE, FREE_SIZE, free)
    struct.pack_into("<QI", args, 0x60, VIRT_BASE + DT_PA - PHYS_BASE, tree_bytes)
    args[0x6C:0x6C + len(text)] = text
    struct.pack_into("<Q", args, 0x478, MEM_SIZE)
    return bytes(args)


def build(name: str, sources: list[Path], work: Path, machine: Machine, *flags: str) -> tuple[bytes, dict[str, int]]:
    elf, binary = work / f"{name}.elf", work / f"{name}.bin"
    run(tool("gcc"), *CFLAGS, f"-I{HERE}", f"-DWDT_BASE={machine.watchdog:#x}ULL", f"-DLOG_PA={LOG_PA:#x}ULL",
        f"-DLOG_BYTES={LOG_BYTES:#x}u", f"-DGICD_PA={machine.gicd[0]:#x}ULL", f"-DGICR_PA={machine.gicr[0]:#x}ULL", f"-DNET_PA={NET_PA:#x}ULL", f"-DFB_PA={FB_PA:#x}ULL", f"-DPICTURES_PA={PICTURES_PA:#x}ULL", *flags, *sources, "-o", elf)
    if "R_AARCH64" in run(tool("readelf"), "-rW", elf):
        raise PackError(f"{name} has relocations, and nobody applies them")
    drop = [f"--remove-section={s}" for s in (".dynamic", ".rela.dyn", ".got", ".got.plt")]
    run(tool("objcopy"), "-O", "binary", *drop, elf, binary)
    symbols = {f[2]: int(f[0], 16) for f in (line.split() for line in run(tool("nm"), elf).splitlines()) if len(f) == 3}
    return binary.read_bytes(), symbols


def build_el2(machine: Machine, entry: int, script: tuple[str, ...], feed_seconds: int, work: Path) -> tuple[bytes, str]:
    """The EL2 stub, with all of its memory, so that the loader cleans the caches there, too; and the script in C"""
    text = "".join(line + "\r" for line in script)
    if any(not (" " <= c <= "~" or c == "\r") for c in text):
        raise PackError("the script has characters that are not plain ASCII")
    quoted = '"' + text.replace("\\", "\\\\").replace('"', '\\"').replace("\r", "\\r").replace("?", "\\?") + '"'
    el2, symbols = build("el2", [CHIP / "rk3588_el2.S", HERE / "cores.S", HERE / "el2.c"], work, machine, "-static", "-Wl,-T", str(CHIP / "rk3588_el2.ld"),
                         f"-Wl,--defsym=el2_pa={EL2_PA:#x}", f"-DKERNEL_ENTRY_PA={entry:#x}", f"-DBOOT_ARGS_PA={BA_PA:#x}", f"-DCLOCK_PA={CLOCK_PA:#x}ULL",
                         f"-DKC_PA={KC_PA:#x}ULL", f"-DMEM_END={MEM_END:#x}ULL", f"-DCORE_SHIFT={machine.core_shift}", f"-DCORES_MAX={CORES_MAX}",
                         f"-DFEED_SECONDS={feed_seconds}", f"-DSCRIPT={quoted}", *([f"-DUSB_PA={machine.usb:#x}ULL", f"-DUSB_INTERRUPT={USB_INTERRUPT}u"] if machine.usb else []), *([f"-DUSB_CYCLES={machine.usb_cycles}u", "-DUSB_TRACE"] if machine.usb_cycles else []), *(["-DDISPLAY", "-DKEYBOARD"] if machine.display else []), *(["-DSTORAGE_CALL=0xc2000276ULL"] if machine.ufs and machine.ufs[1] else []), *(["-DQUIET"] if machine.quiet else []))
    if symbols["__bss_end"] > EL2_PA + EL2_BYTES:
        raise PackError("the EL2 stub is too large")
    return el2 + bytes(EL2_BYTES - len(el2)), quoted


def make_probe(machine: Machine, feed_seconds: int, work: Path) -> bytes:
    """The image for stage 2: probe.c in the kernel's place, and a pattern where the RAM disk goes. Nothing from Apple."""
    el2, script = build_el2(machine, KC_PA, ("echo hello",), feed_seconds, work)
    words = PROBE_BYTES // 8
    pattern = struct.pack(f"<{words}Q", *((i * 0x9E3779B97F4A7C15) & (1 << 64) - 1 for i in range(1, words + 1)))
    probe, symbols = build("probe", [HERE / "probe_start.S", HERE / "probe.c"], work, machine, "-static", "-Wl,-T", str(CHIP / "rk3588_el2.ld"),
                           f"-Wl,--defsym=el2_pa={KC_PA:#x}", f"-DCLOCK_PA={CLOCK_PA:#x}ULL", f"-DMEM_END={MEM_END:#x}ULL", f"-DPATTERN_PA={RD_PA:#x}ULL",
                           f"-DPATTERN_BYTES={PROBE_BYTES:#x}ULL", f"-DSCRIPT={script}")
    probe += bytes(symbols["__bss_end"] - KC_PA - len(probe))
    return assemble(machine, (("EL2 stub", EL2_PA, EL2_PA + EL2_BYTES, el2), ("description", CONFIG_PA, CONFIG_PA + CONFIG_BYTES, description()),
                              ("probe", KC_PA, DT_PA, probe), ("pattern", RD_PA, MEM_END, pattern)), work)


def write_disk(apfs: Path, isc: Path | None, programs: list[Path], to: Path) -> int:
    """A disk for the kernel's RAM disk: Apple's file system as it is, programs from ../macos as the partitions from the second on
    (in the shell: dd if=/dev/disk0s2 of=/mnt1/NAME, with a tmpfs on /mnt1), and the container for the settings of a Mac's hardware,
    without which Recovery does not start."""
    sector, entries = 512, bytearray(128 * 128)
    table = len(entries) // sector
    parts = [("7C3457EF-0000-11AA-AA11-00306543ECAC", "ramdisk", apfs)]
    for i, program in enumerate(programs):
        parts.append(("0FC63DAF-8483-4772-8E79-3D69D8477DE4", f"program{i + 1 if i else ''}", program))
    if isc:
        parts.append(("69646961-6700-11AA-AA11-00306543ECAC", "isc", isc))
    with to.open("wb") as disk:
        at = 40
        for i, (kind, name, path) in enumerate(parts):
            sectors = -(-path.stat().st_size // sector)
            struct.pack_into("<16s16sQQQ72s", entries, 128 * i, uuid.UUID(kind).bytes_le, uuid.uuid5(uuid.NAMESPACE_OID, name).bytes_le, at, at + sectors - 1, 0,
                             name.encode("utf-16-le"))
            disk.seek(at * sector)
            with path.open("rb") as content:
                shutil.copyfileobj(content, disk, 16 << 20)
            at = -(-(at + sectors) // 8) * 8
        total, own = at + table + 1, uuid.uuid5(uuid.NAMESPACE_OID, to.name).bytes_le

        def head(here: int, other: int, table_at: int) -> bytes:
            fields = [b"EFI PART", 0x10000, 92, 0, 0, here, other, 2 + table, at - 1, own, table_at, 128, 128, zlib.crc32(entries)]
            fields[3] = zlib.crc32(struct.pack("<8sIIIIQQQQ16sQIII", *fields))
            return struct.pack("<8sIIIIQQQQ16sQIII", *fields).ljust(sector, b"\0")

        disk.seek(0)
        disk.write(bytes(446) + struct.pack("<B3sB3sII", 0, b"\0\x02\0", 0xEE, b"\xff\xff\xff", 1, total - 1) + bytes(48) + b"\x55\xaa")
        disk.write(head(1, total - 1, 2) + entries)
        disk.seek(at * sector)
        disk.write(entries + head(total - 1, 1, at))
    return total * sector


def hashes(program: bytes) -> list[str]:
    """What the kernel knows a signed program by: one hash for each processor that it is built for"""
    sys.path[:0] = [str(MALUM / "core/installer")]
    import installed
    magic, count = struct.unpack_from(">2I", program)
    if magic != 0xCAFEBABE:
        return [installed.code_hash(program)]
    places = [struct.unpack_from(">5I", program, 8 + 20 * i)[2:4] for i in range(count)]
    return [installed.code_hash(program[at:at + size]) for at, size in places]


def hashes_of(program: Path) -> list[str]:
    """The same of a file. Where the build has noted a hash beside it, it has to be that one: then both are from the same build"""
    real, noted = hashes(program.read_bytes()), program.with_suffix(".cdhash")
    if noted.exists() and [noted.read_text().strip()] != real:
        raise PackError(f"{program} has the hash {' '.join(real)}, but {noted} says {noted.read_text().strip()}: copy or build both together")
    return real


def trust_program(trust: bytes, programs: list[Path]) -> bytes:
    """Apple's trust cache, and one of its own for the programs"""
    apple, ours = trustcache(trust), sorted({h for p in programs for h in hashes_of(p)})
    if not ours:
        return apple
    own = struct.pack("<I16sI", 1, uuid.uuid4().bytes, len(ours)) + b"".join(bytes.fromhex(h) + b"\2\0" for h in ours)
    return struct.pack("<III", 2, 12, len(apple) - 8 + 12) + apple[8:] + own


def merge_trust(files: list[Path], programs: list[Path]) -> bytes:
    """One trust cache for an installed macOS and its cryptexes, as Malum's malum_pack.py makes it: the kernel takes only two, and the
    conditions for a program's start (constraint category, byte 22) are gone, as they do not hold on a system volume without its seal."""
    entries = {}
    for path in files:
        data = trustcache(path.read_bytes())[8:]
        version, count = struct.unpack_from("<I", data)[0], struct.unpack_from("<I", data, 20)[0]
        size = {1: 22, 2: 24}[version]
        if len(data) < 24 + count * size:
            raise PackError(f"{path} is too short")
        for at in range(24, 24 + count * size, size):
            entries.setdefault(data[at:at + 20], data[at:at + 22] + b"\0\0")
    for own in (bytes.fromhex(h) for p in programs for h in hashes_of(p)):
        entries[own] = own + b"\2\0\0\0"
    return struct.pack("<II", 1, 8) + struct.pack("<I16sI", 2, uuid.uuid4().bytes, len(entries)) + b"".join(entries[k] for k in sorted(entries))


def volume_group(image: Path) -> bytes:
    """Of the installed macOS in a disk image, as text: the first volume's, which image/build_image.py has made to be System"""
    sys.path[:0] = [str(MALUM / "core/installer")]
    import gpt
    from apfs_read import Container
    with image.open("rb") as disk:
        start = next(p["first_lba"] for p in gpt.partitions(disk) if p["type"].upper().startswith("7C3457EF-"))
        return str(uuid.UUID(bytes=Container(disk, start * 512).volumes[0].sb["volume_group"])).upper().encode() + b"\0"


def check_program(image: Path, program: Path) -> None:
    """macOS loads the plug-in on its disk only if the trust cache made here has its hashes. Else WindowServer finds no GPU, and starts for ever"""
    sys.path[:0] = [str(MALUM / "core/installer")]
    import gpt
    import installed
    image, real, path = image.resolve(), hashes_of(program), PLUGIN.format(program.name)
    for left in reversed(range(installed.TRIES)):  # a running macOS can use a block again between two reads
        try:
            with image.open("rb") as plain:
                start = next(p["first_lba"] for p in gpt.partitions(plain) if p["type"].upper().startswith("7C3457EF-"))
            disk = installed.Disk(image, image.parent / "overlay")
            there = hashes(installed.read_file(installed.Installed(disk, start * installed.SECTOR).volumes[0], path))
            break
        except FileNotFoundError:
            raise PackError(f"the installed macOS has no {path}: put it there first, or give --other-program") from None
        except (installed.ApfsError, struct.error):
            if not left:
                raise
    if there != real:
        raise PackError(f"the plug-in on the disk of the installed macOS is another one than --program: {' '.join(there)} on the disk, {' '.join(real)} in "
                        f"{program}. Put that one on the disk, or give --other-program if the program is not the plug-in")


def make_image(machine: Machine, kernel: bytes, stock_tree: bytes, disk_bytes: int, trust: bytes, extra: str,
               shell: bool, system_root: bytes | None, script: tuple[str, ...], feed_seconds: int, work: Path, no_vm: bool = False) -> bytes:
    """All but the RAM disk, which goes to RD_PA from a file of its own"""
    if RD_PA + disk_bytes > MEM_END - (1 << 30):
        raise PackError("the RAM disk leaves less than 1 GiB for macOS")
    tree = device_tree(stock_tree, machine, len(trust), disk_bytes, system_root, no_vm)
    el2, _ = build_el2(machine, ENTRY_PA, script, feed_seconds, work)
    args = boot_args(len(tree), disk_bytes, extra, shell)
    pieces = (("EL2 stub", EL2_PA, EL2_PA + EL2_BYTES, el2), ("description", CONFIG_PA, CONFIG_PA + CONFIG_BYTES, description()), ("trust cache", TC_PA, TC_END, trust),
              ("kernel", KC_PA, DT_PA, patch_pieces(patch_first_table(patch_core_number(patch_private_interrupts(patch_hypervisor_pages(patch_console(rk3588_timer_irq.patch_image(kernel)))))), work)), ("device tree", DT_PA, BA_PA, tree),
              ("boot_args", BA_PA, RD_PA, args))
    return assemble(machine, pieces, work)


def assemble(machine: Machine, pieces: tuple[tuple[str, int, int, bytes], ...], work: Path) -> bytes:
    """The loader, the pieces (name, place, limit, content) behind it, and the plan that says where they go"""
    loader, symbols = build("loader", [HERE / "start.S", HERE / "loader.c"], work, machine, "-fpie", "-fno-plt", "-static-pie",
                            "-Wl,--no-dynamic-linker", "-Wl,-z,text", "-Wl,--no-warn-rwx-segments", "-Wl,-T",
                            str(CHIP / "rk3588_loader.ld"), f"-DFDT_PA={FDT_PA:#x}ULL", f"-DFDT_BYTES={FDT_BYTES:#x}ULL",
                            "-DPIECES=" + ",".join(f"{{{a:#x}ULL,{b:#x}ULL}}" for a, b in (*PIECES, (TC_PA, TC_END), (MAIN_PA, MEM_END))))
    image = bytearray(loader) + bytes(-(-symbols["__bss_end"] // BEHIND) * BEHIND - len(loader))
    copies = []
    for name, first, limit, content in pieces:
        size = -(-len(content) // LINE) * LINE
        if first + size > limit:
            raise PackError(f"the {name} ends at {first + size:#x}, after {limit:#x}")
        copies.append((len(image), first, size))
        image += content + bytes(size - len(content))
    PLAN.pack_into(image, symbols["loader_plan"], PLAN_MAGIC, len(copies), len(image), EL2_PA, PHYS_BASE, MEM_END)
    for i, copy in enumerate(copies):
        COPY.pack_into(image, symbols["loader_plan"] + PLAN.size + i * COPY.size, *copy)
    if image[0x38:0x3C] != b"ARM\x64":
        raise PackError("the loader does not start with the header of an arm64 Image")
    struct.pack_into("<Q", image, 0x10, len(image))
    return bytes(image)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--machine", choices=MACHINES, required=True)
    ap.add_argument("--vm", action="store_true", help="an installed macOS on the Astro: leave it believing that it is a virtual machine. It then has no brightness")
    ap.add_argument("--extra-args", default="", help="more boot-args for the kernel")
    ap.add_argument("--kernel", type=Path, default=HERE.parent / "build/kext/vma2_astro.img",
                    help="what kext/build.py made, or Malum's build/work/vma2_arm64_e.img without our drivers")
    ap.add_argument("--script", action="append", help="a line for the shell; can be given more than once (default: %s)" % "; ".join(SCRIPT))
    ap.add_argument("--quiet", action="store_true", help="after the script, leave out the lines that Recovery's services print by the hundred")
    ap.add_argument("--recovery", action="store_true", help="Apple's Recovery system instead of the smaller one that installs macOS")
    ap.add_argument("--installed", type=Path, metavar="IMAGE", help="an installed macOS from image/build_image.py, over the network disk (Malum's pi5_netdisk_server.py); no RAM disk")
    ap.add_argument("--ufs-write", metavar="UUID[,UUID]", type=lambda s: tuple(uuid.UUID(n) for n in s.split(",")), default=(),
                    help="macOS may write to its own storage, but only in these partitions (docs/storage-plan.md); without it, it can only read")
    ap.add_argument("--from-ufs", action="store_true", help="with --installed and --ufs-write: macOS starts from the built-in storage and not over the network")
    ap.add_argument("--multi-user", action="store_true", help="boot all the way and not to the shell")
    ap.add_argument("--other-program", action="store_true", help="with --installed: --program need not be the plug-in that is on its disk")
    ap.add_argument("--program", type=Path, action="append", default=[], help="one that macos/build.py has made, for the second partition of the RAM disk; or the program of our "
                    "plug-in, AstroG57Metal.bundle/Contents/MacOS/AstroG57Metal. Each further one is the next partition. macOS gets to trust them")
    ap.add_argument("--probe", action="store_true", help="the test program of stage 2 instead of macOS; needs no Apple files")
    ap.add_argument("--feed-seconds", type=int,
                    help=f"how long the watchdog is fed; the board resets up to 31 s later (default: {FEED_SECONDS}, --probe {PROBE_SECONDS})")
    ap.add_argument("--usb-cycles", type=int, default=0, help="a test: leave the USB cable and come back this many times")
    ap.add_argument("--cores", type=lambda s: tuple(int(n) for n in s.split(",")), default=(0,), help="those for macOS, 0 first; the Astro's 4 to 7 are the fast ones (default: 0)")
    ap.add_argument("--out", type=Path)
    ap.add_argument("--disk", type=Path, help="where the RAM disk goes (default: build/boot/restore.disk or recovery.disk)")
    args = ap.parse_args()
    machine = replace(MACHINES[args.machine], usb_cycles=args.usb_cycles, quiet=args.quiet, cores=args.cores, ufs_write=args.ufs_write)
    if len(args.ufs_write) > 2 or len(set(args.ufs_write)) != len(args.ufs_write):
        ap.error("--ufs-write: one or two different partitions")
    if args.from_ufs and not (args.installed and args.ufs_write):
        ap.error("--from-ufs needs --installed and --ufs-write")
    if args.ufs_write:
        args.extra_args += " astro_ufs=2"
    if args.cores[0] != 0 or len(set(args.cores)) != len(args.cores) or not all(0 <= n < CORES_MAX for n in args.cores):
        ap.error(f"--cores: 0 first, then others below {CORES_MAX}, each once")
    board = args.machine == "astro" and args.installed is not None and not args.vm
    out = args.out or HERE.parent / f"build/boot/{'probe' if args.probe else 'astrocrisp'}-{args.machine}.img"
    head = subprocess.run(["git", "-C", MALUM, "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
    if head != MALUM_COMMIT:
        print(f"warning: {MALUM} is at {head or 'no commit'}, not at {MALUM_COMMIT}", file=sys.stderr)
    build = HERE.parent / "build"
    system, trusted = (build / "recovery/4.apfs", "022-22150-178.dmg.aea") if args.recovery else (build / "recovery/restore.apfs", "141-12288-179.dmg")
    files = [args.kernel] + [MALUM / "build" / f for f in ("downloads/macos27-27.2.1-26B131/DeviceTree.vma2macosap.bin", f"macos27-rootfs/{trusted}.trustcache")]
    disk = args.disk or build / f"boot/{'recovery' if args.recovery else 'restore'}.disk"
    try:
        with tempfile.TemporaryDirectory() as work:
            if args.probe:
                image = make_probe(machine, args.feed_seconds or PROBE_SECONDS, Path(work))
            else:
                kernel, tree, trust = (f.read_bytes() for f in files)
                if args.installed:
                    for program in args.program if not args.other_program else ():
                        check_program(args.installed, program)
                    disk_bytes, args.multi_user, root = 0, True, volume_group(args.installed)
                    args.extra_args += " astro_ufs_root=1" if args.from_ufs else " malum_netdisk=2"
                    if board:  # without a watchdog and a PMIC macOS restarts, if it isn't a virtual machine
                        args.extra_args += " astro_watchdog=1 astro_pmu=1"
                    trusted = merge_trust([MALUM / f"build/macos27-rootfs/{f}.trustcache" for f in INSTALLED], args.program)
                else:
                    disk_bytes = write_disk(system, build / "recovery/isc.apfs" if args.recovery else None, args.program, disk)
                    trusted, root = trust_program(trust, args.program), RECOVERY_UUID if args.recovery else None
                image = make_image(machine, kernel, tree, disk_bytes, trusted, args.extra_args, not args.multi_user, root, tuple(args.script or SCRIPT),
                                   args.feed_seconds or FEED_SECONDS, Path(work), board)
    except (OSError, ValueError) as error:
        raise SystemExit(f"pack.py: {error}") from None
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(image)
    print(f"{out}: {len(image) / 2**20:.0f} MiB, SHA-256 {hashlib.sha256(image).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
