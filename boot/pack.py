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
from rk3588_boot_data import KERNEL_ENTRY_VA, NOT_THERE, PREBOOT_UUID, VIRT_BASE  # noqa: E402

EL2_PA, EL2_BYTES = 0x7800_0000, 0x2_0000
FDT_PA, FDT_BYTES = 0x7820_0000, 0x10_0000
RECOVERY_UUID = b"F8F791DE-D5B6-45E2-8E34-CA058F274722\0"  # of the volume in 022-22150-178.dmg
INSTALLED = ("141-12228-174.dmg.aea", "141-12293-176.dmg.aea", "141-12233-179.dmg")  # the system and its two cryptexes
LOG_PA, LOG_BYTES = 0x4D09_F000, 0x4_0000
CONFIG_PA, CONFIG_BYTES = 0x7C00_0000, 0x10_0000  # the message address is its last word
# Two devices that are only pages of RAM: the serial port, which the patched kernel maps and never touches, and a PL031
# clock, whose seconds the EL2 stub counts. Without a clock the kernel waits a minute for one, longer than the watchdog.
UART_PA, CLOCK_PA, RAM_DEVICES = CONFIG_PA + 0x1_0000, CONFIG_PA + 0x2_0000, (CONFIG_PA + 0x1_0000, 0x2_0000)
NET_PA, NET_BYTES = CONFIG_PA + 0x4_0000, 0x4_4000  # the rings of net.h, for the driver in kext/
FB_PA, FB_BYTES = 0x7000_0000, 1080 * 2340 * 4  # reserved in Linux, too, and outside of macOS's memory
PICTURES_PA = 0x7100_0000  # what picture.h describes, for the display driver in kext/
PHYS_BASE, MEM_END = 0x1_40F0_4000, 0x2_3FFF_C000
MEM_SIZE = MEM_END - PHYS_BASE
TC_PA = PHYS_BASE
KC_PA = 0x1_4100_4000
DT_PA = 0x1_4620_0000
BA_PA = 0x1_4628_0000
RD_PA = 0x1_4640_0000
ENTRY_PA = KERNEL_ENTRY_VA - VIRT_BASE + PHYS_BASE
assert (PHYS_BASE - VIRT_BASE) % (32 << 20) == 0
TIMER_HZ = 13_000_000
CPU_HZ = 2_000_000_000  # only what the kernel says; the core runs as Linux has left it
BOOT_ARGS = "debug=0x14e serial=3 -v -noprogressonce keepsyms=1 -vm_compressor_wk_sw astro_ip=1"
SCRIPT = ("uname -a", "sysctl hw.memsize hw.ncpu", "ls /")
FEED_SECONDS, PROBE_SECONDS = 180, 10
PROBE_BYTES = 16 << 20
CORES_MAX = 8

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
    core_shift: int = 0  # where a core's number is in MPIDR
    cores: tuple[int, ...] = (0,)  # those that macOS gets; the first one is the one that boots


MACHINES = {
    "astro": Machine((0x0C00_0000, 0x1400_0000), (0x0C00_0000, 0x1_0000), (0x0C04_0000, 0x10_0000), 0x1000_7000, 0x1120_0000, display=True,
                     gpu=(0x1300_0000, 32 + 365, 32 + 364, 32 + 363), core_shift=8),
    # The watchdog is a page of RAM, which run_qemu.py reads.
    "qemu": Machine((0x0800_0000, 0x3800_0000), (0x0800_0000, 0x1_0000), (0x080A_0000, 0x10_0000), 0x7840_0000),
}


class PackError(ValueError):
    pass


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


def device_tree(stock: bytes, machine: Machine, trust_bytes: int, ramdisk_bytes: int, system_root: bytes | None) -> bytes:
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
    bank = 0x4000
    variables = empty_bank(NVRAMBootSpec(format="chrp-v2", bank_size=bank, bank_count=1, common_end=0x2000))
    dt.put(chosen, "nvram-proxy-data", variables)
    dt.put(chosen, "malum-nvram-bank", variables)  # for Malum's nvram_controller.cpp: macOS removes the other one
    for name, value in (("nvram-bank-size", bank), ("nvram-bank-count", 1), ("nvram-current-bank", 0), ("nvram-total-size", bank)):
        dt.put(chosen, name, struct.pack("<I", value))
    dt.set("/device-tree/memory", "reg", struct.pack("<QQ", PHYS_BASE, MEM_SIZE))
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
    return dt.serialize()


def boot_args(tree_bytes: int, ramdisk_bytes: int, extra: str, shell: bool) -> bytes:
    """struct boot_args, revision 2, version 2 (xnu, pexpert/pexpert/arm64/boot.h)"""
    text = " ".join(p for p in (BOOT_ARGS, extra.strip(), "rd=disk1s1" if ramdisk_bytes else "", "-s" if shell else "") if p).encode()
    if len(text) > 1023:
        raise PackError(f"{len(text)} bytes of boot-args; there is room for 1023")
    free = (RD_PA + ramdisk_bytes + 0x3F_FFFF) & ~0x3F_FFFF
    args = bytearray(0x1000)
    struct.pack_into("<HH", args, 0, 2, 2)
    struct.pack_into("<QQQQ", args, 8, VIRT_BASE, PHYS_BASE, MEM_SIZE, free)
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
                         f"-DFEED_SECONDS={feed_seconds}", f"-DSCRIPT={quoted}", *([f"-DUSB_PA={machine.usb:#x}ULL"] if machine.usb else []), *([f"-DUSB_CYCLES={machine.usb_cycles}u", "-DUSB_TRACE"] if machine.usb_cycles else []), *(["-DDISPLAY", "-DKEYBOARD"] if machine.display else []), *(["-DQUIET"] if machine.quiet else []))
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


def write_disk(apfs: Path, isc: Path | None, program: Path | None, to: Path) -> int:
    """A disk for the kernel's RAM disk: Apple's file system as it is, a program from ../macos as the second partition
    (in the shell: dd if=/dev/disk0s2 of=/mnt1/NAME, with a tmpfs on /mnt1), and the container for the settings of a Mac's hardware,
    without which Recovery does not start."""
    sector, entries = 512, bytearray(128 * 128)
    table = len(entries) // sector
    parts = [("7C3457EF-0000-11AA-AA11-00306543ECAC", "ramdisk", apfs)]
    if program:
        parts.append(("0FC63DAF-8483-4772-8E79-3D69D8477DE4", "program", program))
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


def trust_program(trust: bytes, program: Path | None) -> bytes:
    """Apple's trust cache, and one of its own for the program"""
    apple = trustcache(trust)
    if not program:
        return apple
    own = struct.pack("<I16sI20sBB", 1, uuid.uuid4().bytes, 1, bytes.fromhex(program.with_suffix(".cdhash").read_text()), 2, 0)
    return struct.pack("<III", 2, 12, len(apple) - 8 + 12) + apple[8:] + own


def merge_trust(files: list[Path], program: Path | None) -> bytes:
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
    if program:
        own = bytes.fromhex(program.with_suffix(".cdhash").read_text())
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


def make_image(machine: Machine, kernel: bytes, stock_tree: bytes, disk_bytes: int, trust: bytes, extra: str,
               shell: bool, system_root: bytes | None, script: tuple[str, ...], feed_seconds: int, work: Path) -> bytes:
    """All but the RAM disk, which goes to RD_PA from a file of its own"""
    if RD_PA + disk_bytes > MEM_END - (1 << 30):
        raise PackError("the RAM disk leaves less than 1 GiB for macOS")
    tree = device_tree(stock_tree, machine, len(trust), disk_bytes, system_root)
    el2, _ = build_el2(machine, ENTRY_PA, script, feed_seconds, work)
    args = boot_args(len(tree), disk_bytes, extra, shell)
    pieces = (("EL2 stub", EL2_PA, EL2_PA + EL2_BYTES, el2), ("description", CONFIG_PA, CONFIG_PA + CONFIG_BYTES, description()), ("trust cache", TC_PA, KC_PA, trust),
              ("kernel", KC_PA, DT_PA, patch_core_number(patch_private_interrupts(patch_hypervisor_pages(patch_console(rk3588_timer_irq.patch_image(kernel)))))), ("device tree", DT_PA, BA_PA, tree),
              ("boot_args", BA_PA, RD_PA, args))
    return assemble(machine, pieces, work)


def assemble(machine: Machine, pieces: tuple[tuple[str, int, int, bytes], ...], work: Path) -> bytes:
    """The loader, the pieces (name, place, limit, content) behind it, and the plan that says where they go"""
    loader, symbols = build("loader", [HERE / "start.S", HERE / "loader.c"], work, machine, "-fpie", "-fno-plt", "-static-pie",
                            "-Wl,--no-dynamic-linker", "-Wl,-z,text", "-Wl,--no-warn-rwx-segments", "-Wl,-T",
                            str(CHIP / "rk3588_loader.ld"), f"-DFDT_PA={FDT_PA:#x}ULL", f"-DFDT_BYTES={FDT_BYTES:#x}ULL")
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
    ap.add_argument("--extra-args", default="", help="more boot-args for the kernel")
    ap.add_argument("--kernel", type=Path, default=HERE.parent / "build/kext/vma2_astro.img",
                    help="what kext/build.py made, or Malum's build/work/vma2_arm64_e.img without our drivers")
    ap.add_argument("--script", action="append", help="a line for the shell; can be given more than once (default: %s)" % "; ".join(SCRIPT))
    ap.add_argument("--quiet", action="store_true", help="after the script, leave out the lines that Recovery's services print by the hundred")
    ap.add_argument("--recovery", action="store_true", help="Apple's Recovery system instead of the smaller one that installs macOS")
    ap.add_argument("--installed", type=Path, metavar="IMAGE", help="an installed macOS from image/build_image.py, over the network disk (Malum's pi5_netdisk_server.py); no RAM disk")
    ap.add_argument("--multi-user", action="store_true", help="boot all the way and not to the shell")
    ap.add_argument("--program", type=Path, help="one that macos/build.py has made, for the second partition of the RAM disk")
    ap.add_argument("--probe", action="store_true", help="the test program of stage 2 instead of macOS; needs no Apple files")
    ap.add_argument("--feed-seconds", type=int,
                    help=f"how long the watchdog is fed; the board resets up to 31 s later (default: {FEED_SECONDS}, --probe {PROBE_SECONDS})")
    ap.add_argument("--usb-cycles", type=int, default=0, help="a test: leave the USB cable and come back this many times")
    ap.add_argument("--cores", type=lambda s: tuple(int(n) for n in s.split(",")), default=(0,), help="those for macOS, 0 first; the Astro's 4 to 7 are the fast ones (default: 0)")
    ap.add_argument("--out", type=Path)
    ap.add_argument("--disk", type=Path, help="where the RAM disk goes (default: build/boot/restore.disk or recovery.disk)")
    args = ap.parse_args()
    machine = replace(MACHINES[args.machine], usb_cycles=args.usb_cycles, quiet=args.quiet, cores=args.cores)
    if args.cores[0] != 0 or len(set(args.cores)) != len(args.cores) or not all(0 <= n < CORES_MAX for n in args.cores):
        ap.error(f"--cores: 0 first, then others below {CORES_MAX}, each once")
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
                    disk_bytes, args.multi_user, root = 0, True, volume_group(args.installed)
                    args.extra_args += " malum_netdisk=2"
                    trusted = merge_trust([MALUM / f"build/macos27-rootfs/{f}.trustcache" for f in INSTALLED], args.program)
                else:
                    disk_bytes = write_disk(system, build / "recovery/isc.apfs" if args.recovery else None, args.program, disk)
                    trusted, root = trust_program(trust, args.program), RECOVERY_UUID if args.recovery else None
                image = make_image(machine, kernel, tree, disk_bytes, trusted, args.extra_args, not args.multi_user, root, tuple(args.script or SCRIPT),
                                   args.feed_seconds or FEED_SECONDS, Path(work))
    except (OSError, ValueError) as error:
        raise SystemExit(f"pack.py: {error}") from None
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(image)
    print(f"{out}: {len(image) / 2**20:.0f} MiB, SHA-256 {hashlib.sha256(image).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
