#!/usr/bin/env python3
"""Tests on the host for the check of macOS's memory in kexec_load.py, with the memory map of one start of the Astro.
Run: python3 boot/kexec_load_test.py [IMAGE of now] [IMAGE from before the list was in it]"""
import io
import sys
from contextlib import redirect_stdout

from kexec_load import check_pieces, pieces_of
from pack import MAIN_PA, MEM_END, PIECES, TC_END, TC_PA

OURS = [*PIECES, (TC_PA, TC_END), (MAIN_PA, MEM_END)]
IOMEM = """
40000000-4cdfffff : System RAM
  40080000-422dffff : Kernel code
  422e0000-4264ffff : reserved
  42650000-42d9ffff : Kernel data
  47c80000-47d5cfff : reserved
  4bc80000-4bc9cfff : reserved
4ce00000-4d0fffff : reserved
4d100000-4fffffff : System RAM
50000000-528fffff : reserved
52900000-5fffffff : System RAM
  5feff000-5fefffff : reserved
60000000-603fffff : reserved
60400000-6fffffff : System RAM
70000000-709fffff : reserved
70a00000-77feffff : System RAM
77ff0000-77ffffff : reserved
78000000-7fafffff : System RAM
  7dd80000-7fafffff : reserved
7fb00000-7fdfffff : reserved
7fe00000-7feaffff : System RAM
7feb0000-7ffaffff : reserved
7ffb0000-7fffefff : System RAM
  7ffbf000-7fffefff : reserved
7ffff000-7fffffff : reserved
80000000-87ffffff : System RAM
88000000-8cb5ffff : reserved
8cb60000-9daeffff : System RAM
  8e000000-8e90ffff : reserved
9daf0000-9dffffff : reserved
  9daf0000-9dffffff : reserved
9e000000-bdffffff : System RAM
  9e000000-bdffffff : reserved
be000000-be5fffff : reserved
  be000000-be5fffff : reserved
be600000-befcffff : System RAM
befd0000-bfe3ffff : reserved
bfe40000-bff7ffff : System RAM
  bff70000-bff7ffff : reserved
bff80000-bfffffff : reserved
c0000000-fd86ffff : System RAM
  e9800000-fd7fffff : reserved
fd870000-fd9fffff : reserved
fda00000-fdafffff : System RAM
fdb00000-fdb7ffff : reserved
fdb80000-fdbfffff : System RAM
fdc00000-ffffffff : reserved
100000000-13fffefff : System RAM
13ffff000-13fffffff : reserved
140000000-23fffefff : System RAM
  235000000-23edfffff : reserved
  23ee06000-23eec5fff : reserved
  23eec6000-23eec6fff : reserved
  23eec7000-23efd6fff : reserved
  23efd9000-23efd9fff : reserved
  23efda000-23efdafff : reserved
  23efdb000-23efddfff : reserved
  23efde000-23eff1fff : reserved
  23eff2000-23eff2fff : reserved
  23eff3000-23f064fff : reserved
  23f065000-23fffefff : reserved
23ffff000-23fffffff : reserved
"""
MEMBLOCK = """
   0: 0x0000000040080000..0x00000000422dffff    0 NONE
   1: 0x0000000042650000..0x0000000042d9ffff    0 NONE
   2: 0x000000004bc80000..0x000000004bc9c588    0 NONE
   3: 0x000000005feff000..0x000000005fefffff    0 RSV_KERN
   4: 0x000000007dd80000..0x000000007fafffff    0 NONE
   5: 0x000000007ffbf000..0x000000007fffefff    0 NONE
   6: 0x000000008e000000..0x000000008e90ffff    0 NONE
   7: 0x000000009daf0000..0x000000009dffffff    0 RSV_KERN
   8: 0x000000009e000000..0x00000000bdffffff    0 NONE
   9: 0x00000000be000000..0x00000000be5fffff    0 RSV_KERN
  10: 0x00000000bff70000..0x00000000bff7ffff    0 NONE
  11: 0x00000000e9800000..0x00000000fd7fffff    0 RSV_KERN
  12: 0x0000000235000000..0x000000023edfffff    0 RSV_KERN
  13: 0x000000023ee06000..0x000000023eec5fff    0 RSV_KERN
  14: 0x000000023eec6bc0..0x000000023eec6fc7    0 RSV_KERN
  15: 0x000000023eec7000..0x000000023efd6fff    0 RSV_KERN
  16: 0x000000023efd9140..0x000000023efd9787    0 RSV_KERN
  17: 0x000000023efd97c0..0x000000023efd981f    0 RSV_KERN
  18: 0x000000023efd9840..0x000000023efd99c7    0 RSV_KERN
  19: 0x000000023efd9a00..0x000000023efd9c47    0 RSV_KERN
  20: 0x000000023efd9c80..0x000000023efda186    0 RSV_KERN
  21: 0x000000023efda1c0..0x000000023efda6c6    0 RSV_KERN
  22: 0x000000023efda700..0x000000023efdd12f    0 RSV_KERN
  23: 0x000000023efdd140..0x000000023efdd19f    0 RSV_KERN
  24: 0x000000023efdd1c0..0x000000023efdd1c7    0 RSV_KERN
  25: 0x000000023efdd200..0x000000023eff1ec7    0 RSV_KERN
  26: 0x000000023eff1ef8..0x000000023eff1f26    0 RSV_KERN
  27: 0x000000023eff1f28..0x000000023eff1f54    0 RSV_KERN
  28: 0x000000023eff1f58..0x000000023eff1f84    0 RSV_KERN
  29: 0x000000023eff1f88..0x000000023eff1fb6    0 RSV_KERN
  30: 0x000000023eff1fb8..0x000000023eff1fe6    0 RSV_KERN
  31: 0x000000023eff1fe8..0x000000023eff2013    0 RSV_KERN
  32: 0x000000023eff2018..0x000000023f064fdf    0 RSV_KERN
  33: 0x000000023f065000..0x000000023fffefff    0 RSV_KERN
"""
LOG = """
OF: reserved mem: 0x000000004ce00000..0x000000004cffffff (2048 KiB) nomap non-reusable mblock-5-atf-reserved
OF: reserved mem: 0x000000004d000000..0x000000004d00ffff (64 KiB) nomap non-reusable mblock-13-ram_console
OF: reserved mem: 0x000000004d010000..0x000000004d0effff (896 KiB) nomap non-reusable mblock-14-pstore
OF: reserved mem: 0x000000004d0f0000..0x000000004d0fffff (64 KiB) nomap non-reusable mblock-15-minirdump
OF: reserved mem: 0x0000000050000000..0x00000000528fffff (41984 KiB) nomap non-reusable scp@50000000
OF: reserved mem: 0x000000005feff000..0x000000005fefffff (4 KiB) map non-reusable reserve-memory-dram_r0_dummy_read
OF: reserved mem: 0x0000000060000000..0x00000000603fffff (4096 KiB) nomap non-reusable consys-emi@60000000
OF: reserved mem: 0x0000000070000000..0x00000000709fffff (10240 KiB) nomap non-reusable astro-fb@70000000
OF: reserved mem: 0x0000000077ff0000..0x0000000077ffffff (64 KiB) nomap non-reusable mblock-18-SPM-reserved
OF: reserved mem: 0x000000007dd80000..0x000000007fafffff (30208 KiB) map non-reusable mblock-16-framebuffer
OF: reserved mem: 0x000000007fb00000..0x000000007fbfffff (1024 KiB) nomap non-reusable mblock-11-MCUPM-reserved
OF: reserved mem: 0x000000007fc00000..0x000000007fdfffff (2048 KiB) nomap non-reusable mblock-8-tee-secmem
OF: reserved mem: 0x000000007feb0000..0x000000007ffaffff (1024 KiB) nomap non-reusable mblock-9-SSPM-reserved
OF: reserved mem: 0x000000007ffbf000..0x000000007fffefff (256 KiB) map non-reusable mblock-4-log_store
OF: reserved mem: 0x000000007ffff000..0x000000007fffffff (4 KiB) nomap non-reusable mblock-3-emi_mbist_buf
OF: reserved mem: 0x0000000088000000..0x000000008cb5ffff (77184 KiB) nomap non-reusable mblock-22-ccci
OF: reserved mem: 0x000000008e000000..0x000000008e90ffff (9280 KiB) map non-reusable mblock-21-ap_md_nc_smem
OF: reserved mem: 0x000000009daf0000..0x000000009dffffff (5184 KiB) nomap non-reusable reserve-memory-sspm_share
OF: reserved mem: 0x000000009e000000..0x00000000bdffffff (524288 KiB) map non-reusable mblock-20-md_mem_usage
OF: reserved mem: 0x00000000be000000..0x00000000be5fffff (6144 KiB) nomap non-reusable wifi-reserve-memory
OF: reserved mem: 0x00000000befd0000..0x00000000bfdfffff (14528 KiB) nomap non-reusable mblock-17-vpu_binary
OF: reserved mem: 0x00000000bfe00000..0x00000000bfe3ffff (256 KiB) nomap non-reusable mblock-7-atf-log-reserved
OF: reserved mem: 0x00000000bff70000..0x00000000bff7ffff (64 KiB) map non-reusable mblock-19-ccci_tag_mem
OF: reserved mem: 0x00000000bff80000..0x00000000bfffffff (512 KiB) nomap non-reusable mblock-6-atf-ramdump-reserved
OF: reserved mem: 0x00000000fd870000..0x00000000fd9fffff (1600 KiB) nomap non-reusable mblock-23-DPM-reserved
OF: reserved mem: 0x00000000fdb00000..0x00000000fdb7ffff (512 KiB) nomap non-reusable mblock-12-PICACHU
OF: reserved mem: 0x00000000fdc00000..0x00000000ffffffff (36864 KiB) nomap non-reusable mblock-10-tee-reserved
OF: reserved mem: 0x000000013ffff000..0x000000013fffffff (4 KiB) nomap non-reusable mblock-1-dramc-rk0
OF: reserved mem: 0x000000023fffe000..0x000000023fffefff (4 KiB) map non-reusable reserve-memory-dram_r1_dummy_read
OF: reserved mem: 0x000000023ffff000..0x000000023fffffff (4 KiB) nomap non-reusable mblock-2-dramc-rk1
"""


def said(iomem=IOMEM, memblock=MEMBLOCK, log=LOG, pieces=OURS, tree=0, disk=[]) -> str:
    """What the refusal says, or nothing if it does not refuse."""
    try:
        with redirect_stdout(io.StringIO()):
            check_pieces(pieces, iomem, memblock, log, tree, disk)
    except SystemExit as error:
        return str(error)
    return ""


def moved(text: str, *changes: tuple) -> str:
    for old, new in changes:
        assert old in text, old
        text = text.replace(old, new)
    return text


def expect(what: str, answer: str, *parts: str) -> None:
    good = all(part in answer for part in parts) if parts else not answer
    print(("ok    " if good else "WRONG ") + what + (": " + answer.replace("\n", " |") if answer else ""))
    if not good:
        raise SystemExit(1)


C0 = "c0000000-fd86ffff : System RAM\n"
expect("the start that was saved", said())
# A share without a mapping cuts the RAM in two. Each test also runs without the log, so that the map alone has to be enough.
SSPM = moved(IOMEM, ("9daf0000-9dffffff : reserved\n  9daf0000-9dffffff : reserved\n", "9daf0000-9dffffff : System RAM\n"),
             (C0, "c0000000-dfaeffff : System RAM\ndfaf0000-dfffffff : reserved\n  dfaf0000-dfffffff : reserved\ne0000000-fd86ffff : System RAM\n"))
SSPM_BLOCK = moved(MEMBLOCK, ("0x000000009daf0000..0x000000009dffffff", "0x00000000dfaf0000..0x00000000dfffffff"))
SSPM_LOG = moved(LOG, ("0x000000009daf0000..0x000000009dffffff", "0x00000000dfaf0000..0x00000000dfffffff"))
expect("SSPM share moved", said(SSPM, SSPM_BLOCK, SSPM_LOG), "0xdfaf0000-0xdfffffff is not System RAM", "reserve-memory-sspm_share")
expect("SSPM share moved, no log", said(SSPM, SSPM_BLOCK, ""), "0xdfaf0000-0xdfffffff is not System RAM")
WIFI = moved(IOMEM, ("be000000-be5fffff : reserved\n  be000000-be5fffff : reserved\n", "be000000-be5fffff : System RAM\n"),
             (C0, "c0000000-c0ffffff : System RAM\nc1000000-c15fffff : reserved\n  c1000000-c15fffff : reserved\nc1600000-fd86ffff : System RAM\n"))
WIFI_BLOCK = moved(MEMBLOCK, ("0x00000000be000000..0x00000000be5fffff", "0x00000000c1000000..0x00000000c15fffff"))
WIFI_LOG = moved(LOG, ("0x00000000be000000..0x00000000be5fffff", "0x00000000c1000000..0x00000000c15fffff"))
expect("Wi-Fi pool moved", said(WIFI, WIFI_BLOCK, WIFI_LOG), "0xc1000000-0xc15fffff is not System RAM", "wifi-reserve-memory")
expect("Wi-Fi pool moved, no log", said(WIFI, WIFI_BLOCK, ""), "0xc1000000-0xc15fffff is not System RAM")
# With a mapping: still System RAM, and only "reserved" in it
expect("mapped area of the firmware", said(moved(IOMEM, (C0, C0 + "  c8000000-c80fffff : reserved\n")), MEMBLOCK + " 40: 0x00000000c8000000..0x00000000c80fffff    0 NONE\n"),
       "0xc8000000-0xc80fffff is reserved, and not by Linux")
expect("mapped area placed by Linux for the device tree", said(log=moved(LOG, ("0x000000023fffe000..0x000000023fffefff", "0x00000000f0000000..0x00000000f0000fff"))),
       "0xf0000000-0xf0000fff belongs to reserve-memory-dram_r1_dummy_read")
expect("one page over the end of a piece", said(pieces=[(0xC000_0000, 0xFD87_1000)]), "0xfd870000-0xfd870fff is not System RAM")
expect("one piece over everything", said(pieces=[(0xC000_0000, MEM_END)]), "mblock-23-DPM-reserved", "mblock-12-PICACHU", "mblock-10-tee-reserved", "mblock-1-dramc-rk0")
# Linux started by kexec, as for a try of the boot menu: its device tree is in a piece (seen on the Astro)
TREE = 0x1C589
MOVED = moved(IOMEM, (C0, C0 + "  c8f00000-c8f1cfff : reserved\n"), ("  4bc80000-4bc9cfff : reserved\n", ""))
MOVED_BLOCK = moved(MEMBLOCK, ("0x000000004bc80000..0x000000004bc9c588", "0x00000000c8f00000..0x00000000c8f1c588"))
NOT_FREE = "0xc8f00000-0xc8f1cfff is reserved, and not by Linux"
expect("the device tree is in a piece", said(MOVED, MOVED_BLOCK, tree=TREE))
expect("the same, size not known", said(MOVED, MOVED_BLOCK), NOT_FREE)
expect("an area that is one byte longer than the tree", said(MOVED, MOVED_BLOCK, tree=TREE - 1), NOT_FREE)
expect("an area of whole pages", said(MOVED, moved(MOVED_BLOCK, ("c8f1c588", "c8f1cfff")), tree=0x1D000), NOT_FREE)
expect("two areas as long as the tree", said(MOVED, MOVED_BLOCK + " 41: 0x000000004bc80000..0x000000004bc9c588    0 NONE\n", tree=TREE), NOT_FREE)
expect("an area as long as the tree, but with a name", said(MOVED, MOVED_BLOCK, moved(LOG, ("0x000000023fffe000..0x000000023fffefff", "0x00000000c8f00000..0x00000000c8f1c588")), tree=TREE), "belongs to")
DISK = moved(IOMEM, (C0, C0 + "  c8e20000-c8efdfff : reserved\n"))
DISK_BLOCK = MEMBLOCK + " 41: 0x00000000c8e20000..0x00000000c8efdfff    0 NONE\n"
expect("Linux's RAM disk is in a piece", said(DISK, DISK_BLOCK, disk=[(0xC8E20000, 0xC8EFE000)]))
expect("the same, but it is a page longer than the RAM disk", said(DISK, DISK_BLOCK, disk=[(0xC8E20000, 0xC8EFD000)]), "0xc8efd000-0xc8efdfff is reserved")
CODE = moved(IOMEM, (C0, C0 + "  c8100000-ca35ffff : Kernel code\n  ca360000-ca6cffff : reserved\n  ca6d0000-cae1ffff : Kernel data\n  cae20000-cae20fff : reserved\n"),
             ("  40080000-422dffff : Kernel code\n", ""), ("  42650000-42d9ffff : Kernel data\n", ""))
expect("Linux itself is in a piece, and something right behind it", said(CODE), "\n  0xcae20000-0xcae20fff is reserved")
expect("only Linux itself", said(moved(CODE, ("  cae20000-cae20fff : reserved\n", ""))))
expect("not root", said("00000000-00000000 : System RAM\n  00000000-00000000 : reserved\n"), "as root")
expect("no debugfs", said(memblock=""), "debugfs")

for path, want in zip(sys.argv[1:], (OURS, [])):
    with open(path, "rb") as image:
        found = pieces_of(image.read(0x20000))
    expect(f"{path} has {len(want)} pieces", "" if found == want else f"it has {found}")
