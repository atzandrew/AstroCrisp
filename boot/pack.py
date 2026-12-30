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
LOG_PA, LOG_BYTES = 0x4D09_F000, 0x4_0000
CONFIG_PA, CONFIG_BYTES = 0x7C00_0000, 0x10_0000  # the message address is its last word
# Two devices that are only pages of RAM: the serial port, which the patched kernel maps and never touches, and a PL031
# clock, whose seconds the EL2 stub counts. Without a clock the kernel waits a minute for one, longer than the watchdog.
UART_PA, CLOCK_PA, RAM_DEVICES = CONFIG_PA + 0x1_0000, CONFIG_PA + 0x2_0000, (CONFIG_PA + 0x1_0000, 0x2_0000)
NET_PA, NET_BYTES = CONFIG_PA + 0x4_0000, 0x2_4000  # the rings of net.h, for the driver in kext/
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
    display: bool = False   # the panel and the keyboard; else the picture is only in memory


MACHINES = {
    "astro": Machine((0x0C00_0000, 0x1400_0000), (0x0C00_0000, 0x1_0000), (0x0C04_0000, 0x10_0000), 0x1000_7000, 0x1120_0000, display=True),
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


def device_tree(stock: bytes, machine: Machine, trust_bytes: int, ramdisk_bytes: int) -> bytes:
    """Apple's tree of its virtual machine, changed to one core of the Astro. After Malum's rk3588_boot_data.py."""
    dt = DeviceTree(stock)
    dt.resolve_placeholders()
    chosen, product, cpu, io = ("/device-tree/" + n for n in ("chosen", "product", "cpus/cpu0", "arm-io"))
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
    dt.put(chosen, "nvram-proxy-data",
           empty_bank(NVRAMBootSpec(format="chrp-v2", bank_size=bank, bank_count=1, common_end=0x2000)))
    for name, value in (("nvram-bank-size", bank), ("nvram-bank-count", 1), ("nvram-current-bank", 0), ("nvram-total-size", bank)):
        dt.put(chosen, name, struct.pack("<I", value))
    dt.set("/device-tree/memory", "reg", struct.pack("<QQ", PHYS_BASE, MEM_SIZE))
    dt.put(f"{chosen}/memory-map", "TrustCache", struct.pack("<QQ", TC_PA, trust_bytes))
    dt.put(chosen, "boot-ramdmg-size", struct.pack("<Q", ramdisk_bytes))
    dt.put(chosen, "boot-ramdmg-extents", struct.pack("<QQ", RD_PA, ramdisk_bytes))
    dt.put(chosen, "apfs-preboot-uuid", PREBOOT_UUID)
    dt.set(product, "product-name", b"Astro Slide 5G\0")
    dt.set(product, "product-description", b"Astro Slide 5G running AstroCrisp\0")
    dt.put(product, "product-soc-name", b"MediaTek MT6873\0")
    for path in list(dt.children["/device-tree/cpus"]):
        if path != cpu:
            remove(dt, path)
    dt.set(cpu, "reg", struct.pack("<I", 0))
    dt.set(cpu, "cpu-id", struct.pack("<I", 0))
    dt.set(cpu, "state", b"running\0")
    for name, hz in (("timebase-frequency", TIMER_HZ), ("fixed-frequency", TIMER_HZ), ("clock-frequency", CPU_HZ)):
        dt.set(cpu, name, struct.pack("<Q", hz))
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
    return dt.serialize()


def boot_args(tree_bytes: int, ramdisk_bytes: int, extra: str) -> bytes:
    """struct boot_args, revision 2, version 2 (xnu, pexpert/pexpert/arm64/boot.h)"""
    text = " ".join(p for p in (BOOT_ARGS, extra.strip(), "rd=disk1s1 -s") if p).encode()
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
    el2, symbols = build("el2", [CHIP / "rk3588_el2.S", HERE / "el2.c"], work, machine, "-static", "-Wl,-T", str(CHIP / "rk3588_el2.ld"),
                         f"-Wl,--defsym=el2_pa={EL2_PA:#x}", f"-DKERNEL_ENTRY_PA={entry:#x}", f"-DBOOT_ARGS_PA={BA_PA:#x}", f"-DCLOCK_PA={CLOCK_PA:#x}ULL",
                         f"-DFEED_SECONDS={feed_seconds}", f"-DSCRIPT={quoted}", *([f"-DUSB_PA={machine.usb:#x}ULL"] if machine.usb else []), *([f"-DUSB_CYCLES={machine.usb_cycles}u", "-DUSB_TRACE"] if machine.usb_cycles else []), *(["-DDISPLAY", "-DKEYBOARD"] if machine.display else []))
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


def add_program(ramdisk: bytes, trust: bytes, program: Path) -> tuple[bytes, bytes]:
    """A program from ../macos as the second partition of the RAM disk, whose file system stays as it is, and its hash in
    a trust cache of its own. In the shell: dd if=/dev/disk0s2 of=/mnt1/NAME, with a tmpfs on /mnt1"""
    content, cdhash = program.read_bytes(), bytes.fromhex(program.with_suffix(".cdhash").read_text())
    header, sector = bytearray(ramdisk[512:604]), 512
    last_usable, entries_at, count, size = *struct.unpack_from("<Q", header, 48), *struct.unpack_from("<QII", header, 72)
    entries = bytearray(ramdisk[entries_at * sector:entries_at * sector + count * size])
    if header[:8] != b"EFI PART" or count < 2 or any(entries[size:2 * size]):
        raise PackError("the RAM disk has no partition table with a free second entry")
    first = -(-(last_usable + 1) // 8) * 8
    last = first + -(-len(content) // sector) - 1
    table = len(entries) // sector
    total = last + 1 + table + 1
    struct.pack_into("<16s16sQQQ72s", entries, size, uuid.UUID("0FC63DAF-8483-4772-8E79-3D69D8477DE4").bytes_le, uuid.uuid4().bytes_le,
                     first, last, 0, "program".encode("utf-16-le"))

    def head(own: int, other: int, at: int) -> bytes:
        struct.pack_into("<I", header, 16, 0)
        struct.pack_into("<QQ", header, 24, own, other)
        struct.pack_into("<Q", header, 48, last)
        struct.pack_into("<Q", header, 72, at)
        struct.pack_into("<I", header, 88, zlib.crc32(entries))
        struct.pack_into("<I", header, 16, zlib.crc32(header))
        return bytes(header).ljust(sector, b"\0")

    disk = bytearray(ramdisk[:(last_usable + 1) * sector]).ljust(total * sector, b"\0")
    struct.pack_into("<I", disk, 446 + 12, total - 1)
    disk[sector:2 * sector] = head(1, total - 1, entries_at)
    disk[entries_at * sector:entries_at * sector + len(entries)] = entries
    disk[first * sector:first * sector + len(content)] = content
    disk[(total - 1 - table) * sector:(total - 1) * sector] = entries
    disk[(total - 1) * sector:] = head(total - 1, 1, total - 1 - table)
    apple = trustcache(trust)
    own = struct.pack("<I16sI20sBB", 1, uuid.uuid4().bytes, 1, cdhash, 2, 0)
    return bytes(disk), struct.pack("<III", 2, 12, len(apple) - 8 + 12) + apple[8:] + own


def make_image(machine: Machine, kernel: bytes, stock_tree: bytes, ramdisk: bytes, trust: bytes, extra: str,
               script: tuple[str, ...], feed_seconds: int, work: Path) -> bytes:
    tree = device_tree(stock_tree, machine, len(trust), len(ramdisk))
    el2, _ = build_el2(machine, ENTRY_PA, script, feed_seconds, work)
    args = boot_args(len(tree), len(ramdisk), extra)
    pieces = (("EL2 stub", EL2_PA, EL2_PA + EL2_BYTES, el2), ("description", CONFIG_PA, CONFIG_PA + CONFIG_BYTES, description()), ("trust cache", TC_PA, KC_PA, trust),
              ("kernel", KC_PA, DT_PA, patch_private_interrupts(patch_hypervisor_pages(patch_console(rk3588_timer_irq.patch_image(kernel))))), ("device tree", DT_PA, BA_PA, tree),
              ("boot_args", BA_PA, RD_PA, args), ("RAM disk", RD_PA, MEM_END - (256 << 20), ramdisk))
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
    ap.add_argument("--program", type=Path, help="one that macos/build.py has made, for the second partition of the RAM disk")
    ap.add_argument("--probe", action="store_true", help="the test program of stage 2 instead of macOS; needs no Apple files")
    ap.add_argument("--feed-seconds", type=int,
                    help=f"how long the watchdog is fed; the board resets up to 31 s later (default: {FEED_SECONDS}, --probe {PROBE_SECONDS})")
    ap.add_argument("--usb-cycles", type=int, default=0, help="a test: leave the USB cable and come back this many times")
    ap.add_argument("--out", type=Path)
    args = ap.parse_args()
    machine = replace(MACHINES[args.machine], usb_cycles=args.usb_cycles)
    out = args.out or HERE.parent / f"build/boot/{'probe' if args.probe else 'astrocrisp'}-{args.machine}.img"
    head = subprocess.run(["git", "-C", MALUM, "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
    if head != MALUM_COMMIT:
        print(f"warning: {MALUM} is at {head or 'no commit'}, not at {MALUM_COMMIT}", file=sys.stderr)
    files = [args.kernel] + [MALUM / "build" / f for f in ("downloads/macos27-27.2.1-26B131/DeviceTree.vma2macosap.bin",
                                           "work/ramdisk_gpt.raw", "macos27-rootfs/141-12288-179.dmg.trustcache")]
    try:
        with tempfile.TemporaryDirectory() as work:
            if args.probe:
                image = make_probe(machine, args.feed_seconds or PROBE_SECONDS, Path(work))
            else:
                kernel, tree, ramdisk, trust = (f.read_bytes() for f in files)
                ramdisk, trust = add_program(ramdisk, trust, args.program) if args.program else (ramdisk, trustcache(trust))
                image = make_image(machine, kernel, tree, ramdisk, trust, args.extra_args, tuple(args.script or SCRIPT),
                                   args.feed_seconds or FEED_SECONDS, Path(work))
    except (OSError, ValueError) as error:
        raise SystemExit(f"pack.py: {error}") from None
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(image)
    print(f"{out}: {len(image) / 2**20:.0f} MiB, SHA-256 {hashlib.sha256(image).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
