#!/usr/bin/env python3
"""Puts AstroCrisp's drivers into Malum's kernel: build/kext/vma2_astro.img, which boot/pack.py uses. With Malum's own
build script and an unchanged checkout; only the list of files is ours. Needs clang, lld and llvm."""
from __future__ import annotations

import os
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "boot"))
import pack  # noqa: E402

sys.path.insert(0, str(pack.MALUM / "core/kext"))
import board_file  # noqa: E402
import build_malum_kext  # noqa: E402
import gen_vma2_kpi  # noqa: E402
import wifi_parts  # noqa: E402

WORK, BUILD = pack.MALUM / "build/work", Path(os.environ.get("KEXT_BUILD", HERE.parent / "build/kext"))
SOURCES = ("astro_entry.cpp", "astro_panic.cpp", "astro_net.cpp", "astro_usb.cpp", "astro_display.cpp", "astro_panel.cpp", "astro_backlight.cpp", "astro_gpu.cpp", "astro_gpu_power.cpp", "astro_jobs.cpp", "astro_heap.cpp", "astro_keyboard.cpp", "astro_touch.cpp", "astro_hid.cpp", "astro_ufs.cpp", "astro_sound.cpp", "astro_thermal.cpp", "astro_smc.cpp", "astro_pwrap.cpp", "astro_rtc.cpp", "astro_watchdog.cpp", "astro_pmu.cpp", "astro_eint.cpp", "astro_side.cpp", "astro_i2c.cpp", "astro_battery.cpp", "netdisk.cpp", "boot_device_rk3588.cpp", "nvram_controller.cpp", "nvram_persist.cpp", "nvram_store.cpp", "astro_service.cpp", "astro_vm.cpp", "g610_interrupts.cpp",
           "rk3588_mali_sync.cpp", "astro_framebuffer.cpp", "astro_frames.cpp", "rk3588_eth_registry.cpp", "osmetaclass_lock.cpp", "kext_runtime.cpp", "g57_driver.cpp", "g57_service.cpp", "g57_memory.cpp") + wifi_parts.SOURCES

# macOS's class for a battery, for astro_battery.cpp
POWER_SOURCE = {name: f"__ZN15IOPMPowerSource{rest}" for name, rest in (
    ("META", "10gMetaClassE"), ("CTOR", "C2EPK11OSMetaClass"), ("INIT", "4initEv"), ("EXTERNAL", "20setExternalConnectedEb"),
    ("CHARGE_CAPABLE", "24setExternalChargeCapableEb"), ("INSTALLED", "19setBatteryInstalledEb"), ("CHARGING", "13setIsChargingEb"),
    ("CURRENT", "18setCurrentCapacityEj"), ("MAX", "14setMaxCapacityEj"), ("TIME", "16setTimeRemainingEi"), ("AMPERAGE", "11setAmperageEi"),
    ("VOLTAGE", "10setVoltageEj"), ("UPDATE", "12updateStatusEv"))} | {"VTABLE": "__ZTV15IOPMPowerSource"}

# macOS's classes for a Mac's controller, for astro_smc.cpp
SMC_SOURCE = {name: f"__ZN{rest}" for name, rest in (("CTOR", "8AppleSMCC2EPK11OSMetaClass"), ("INIT", "8AppleSMC4initEP12OSDictionary"))} | {"FAMILY_VTABLE": "__ZTV14AppleSMCFamily"}
SMC_SLOTS = {"ANSWER": "__ZN14AppleSMCFamily17smcHandleYPCEventEP14SMCParamStructS1_jPy", "COPY": "__ZN14AppleSMCFamily12copyPropertyEPKc"}

# What macOS sees of the GPU is Malum's service for the Mali-G610. These copies are for the Astro's Mali-G57, which draws for our own display.
CREATE_PICTURE = """constexpr uint32_t kPictureFlags = MALUM_MALI_BO_UNMAPPED | 1u << 4; // gpu/metal/present.c asks with it

static IOReturn create_picture(uintptr_t owner, uint64_t n, uint64_t *out) noexcept {
    char name[32]{};
    kpi_proc_selfname(name, sizeof(name));
    if (!g610::plane_rights(kpi_kauth_getuid(), name)) return kIOReturnNotPrivileged;
    Bo b{};
    uint64_t pa = 0;
    b.cpu = astro::display::picture_memory(n, pa);
    if (!b.cpu) return kIOReturnBadArgument;
    if (!reserve(owner, PICTURE_BYTES)) return kIOReturnNoMemory;
    b.cache = kIOMapCopybackCache;
    b.md = kpi_IOMemoryDescriptor_withPhysicalAddress(pa, PICTURE_BYTES, kIODirectionInOut);
    b.wired = b.md && !kpi_IOGeneralMemoryDescriptor_prepare(b.md, kIODirectionInOut);
    if (b.wired && install_buffer(owner, b, PICTURE_BYTES, MALUM_MALI_BO_UNMAPPED, out)) return kIOReturnSuccess;
    drop(b);
    ScopedIoLock guard(lock);
    vm_release_bytes_locked(owner, PICTURE_BYTES);
    return kIOReturnNoMemory;
}

IOReturn create_buffer("""

# For the profiler (kext/gpu_look.hpp): what a program has at an address of the GPU. Nothing is unmapped while its job runs
CLIENT_MEMORY = """const void *client_memory(uintptr_t owner, uint64_t va, uint64_t bytes) noexcept {
    auto &v = vm(owner);
    ScopedIoLock guard(lock);
    for (const auto &m : v.maps) {
        if (!m.size_bytes) break;
        if (va < m.gpu_va || bytes > m.size_bytes || va - m.gpu_va > m.size_bytes - bytes) continue;
        const auto *b = v.find(m.bo_handle);
        return b && b->cpu ? b->cpu + m.bo_offset + (va - m.gpu_va) : nullptr;
    }
    return nullptr;
}

IOReturn run_pinned_submit("""

# A program's page tables: single pages that come when they are needed (gpu_tables.hpp), and none of the pages for the firmware that a G57 has not
TABLES = (
    ("constexpr uint32_t table_bytes = g610::Tables::max_pages * 4096, control_bytes = 3 * kHostPageSize;\n", "", 1),
    ("    platform::DeviceDmaRegion tables, control;\n    g610::Tables tree;\n", """    IOBufferMemoryDescriptor *pages[astro::gpu::Tables::kPages];
    uint32_t page_count;
    astro::gpu::Tables tree;
""", 1),
    ("""    uint8_t *data() const noexcept {
        return static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(control.desc));
    }
""", "", 1),
    ("""        uint64_t bytes = 0;
        const auto from = tree.take_dirty(bytes);
        if (bytes)
            cpu_cache_clean(static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(tables.desc)) +
                                from,
                            bytes);
""", "        tree.clean([](void *at, uint32_t bytes) { cpu_cache_clean(at, bytes); });\n", 1),
    ("""void release(OSObject const *p) noexcept {
""", """// A program that gets no GPU: the reason, for the first ones
void refused(const char *why) noexcept {
    static uint32_t lines;
    if (__atomic_fetch_add(&lines, 1u, __ATOMIC_RELAXED) >= 64u) return;
    char name[32]{};
    kpi_proc_selfname(name, sizeof(name));
    klog("[ASTRO-GPU] no GPU for %s: %s\\n", name, why);
}

// The pages that the tables need for this range. The caller holds the lock, which this gives away while it waits for memory. Access lets no
// other call of this program in meanwhile.
bool supply(Vm &v, uint64_t va, uint64_t bytes) noexcept {
    static_assert(astro::gpu::Tables::kPage == kHostPageSize);
    while (v.tree.missing(va, bytes) > v.tree.spare()) {
        if (v.poisoned || v.page_count == astro::gpu::Tables::kPages || !charge(*v.program, kHostPageSize, 0)) return false;
        v.bytes += kHostPageSize;
        kpi_IOLockUnlock(lock);
        auto *const d = make_pages(kHostPageSize);
        uint64_t n = 0;
        const uint64_t pa = d ? kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(reinterpret_cast<IOMemoryDescriptor *>(d), 0, &n, 0) : 0;
        kpi_IOLockLock(lock);
        if (n < kHostPageSize || !v.tree.give(static_cast<uint64_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(d)), pa)) {
            if (d) release_pages(d);
            v.bytes -= kHostPageSize;
            discharge(*v.program, kHostPageSize);
            return false;
        }
        v.pages[v.page_count++] = d;
    }
    return !v.poisoned;
}

void release(OSObject const *p) noexcept {
""", 1),
    ("    constexpr uint64_t cost = sizeof(Vm) + table_bytes + control_bytes;\n", "    constexpr uint64_t cost = sizeof(Vm);\n", 1),
    ("""        if (!lock || !csf_ready() || clients >= g610::client_limit()) return 0;
        program = program_of(task);
        if (!program || !charge(*program, cost, 0)) return 0;
""", """        if (!lock || !csf_ready()) return refused("it is not ready"), 0;
        if (clients >= g610::client_limit()) return refused("too many programs"), 0;
        program = program_of(task);
        if (!program) return refused("no place for another program"), 0;
        if (!charge(*program, cost, 0)) return refused("the programs' memory is at its limit"), 0;
""", 1),
    ("""        if (v->tables.alloc(table_bytes, kHostPageSize) && v->control.alloc(control_bytes, kHostPageSize)) {
            auto *pool = static_cast<uint64_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(v->tables.desc));
            v->tree.init(pool, v->tables.phys, table_bytes / 4096, bits);
            // Each kernel object gets its own host page. Only one 4 KiB GPU
            // page of each is visible, never the table pool or another VM.
            const uint64_t pa = v->control.phys;
            if (v->tree.map(kGpuCs0RingVa, pa, 4096, false, false, true) &&
                v->tree.map(kGpuSyncVa, pa + kHostPageSize, 4096, true, false, true) &&
                v->tree.map(kGpuHeapCtxVa, pa + 2 * kHostPageSize, 4096, true, false, true)) {
                v->publish();
                return owner;
            }
        }
        v->control.release();
        v->tables.release();
        kpi_IOFreeData(v, sizeof(Vm));
    }
""", """        v->tree.init(bits);
        {
            ScopedIoLock guard(lock);
            if (supply(*v, 0, 0)) { // the root
                v->publish();
                return owner;
            }
        }
        refused("no page for its tables");
        kpi_IOFreeData(v, sizeof(Vm));
    } else
        refused("no memory for its lists");
""", 1),
    ("    v.control.release();\n    v.tables.release();\n", "    for (uint32_t i = 0; i < v.page_count; ++i)\n        release_pages(v.pages[i]);\n", 1),
    ("""void *client_heap_ctx_kmap(uintptr_t owner, uint32_t slot) noexcept {
    if (slot >= kMaxHeapsPerClient) return nullptr;
    return vm(owner).data() + 2 * kHostPageSize + slot * kHeapCtxStride;
}
""", "", 1),
    ("    if (v.poisoned || !bytes || ((va | offset | bytes) & 4095)) return false;\n", "    if (v.poisoned || !bytes || ((va | offset | bytes) & 4095) || !supply(v, va, bytes)) return false;\n", 1),
    ("    auto *ctrl = v.data();\n", "", 1),
    ("owner, v.tree.root(), ctrl,        reinterpret_cast<volatile uint64_t *>(ctrl + kHostPageSize),", "owner, v.tree.root(), nullptr, nullptr,", 1),
)

# The display they work with is ours
DISPLAY = ("#include \"rk3588_display.hpp\"\n", "#include \"astro_display.hpp\"\n", 1)

# Each program that gets no GPU says why. open_vm() does it itself
OPEN = (
    ("    if (self != service || !malum_mali_client_type_matches(type)) return kIOReturnUnsupported;\n    if (!task || task != kpi_current_task()) return kIOReturnNotPrivileged;\n",
     "    if (self != service || !malum_mali_client_type_matches(type)) return refused(\"unknown type\", type), kIOReturnUnsupported;\n    if (!task || task != kpi_current_task()) return refused(\"for another task\", type), kIOReturnNotPrivileged;\n", 1),
    ("    const auto rc = c.owner ? kIOReturnError : kIOReturnNoMemory;\n", "    const auto rc = c.owner ? kIOReturnError : kIOReturnNoMemory;\n    refused(c.owner ? \"IOKit does not start its connection\" : \"IOKit does not open a connection, or see above\", type);\n", 1),
    ("IOReturn open(void *self, task_t task, void *security, uint32_t type, OSDictionary *props,\n", """void refused(const char *why, uint32_t type) noexcept {
    static uint32_t lines;
    if (__atomic_fetch_add(&lines, 1u, __ATOMIC_RELAXED) >= 64u) return;
    char name[32]{};
    kpi_proc_selfname(name, sizeof(name));
    klog("[ASTRO-GPU] refused %s (type %x): %s\\n", name, type, why);
}
IOReturn open(void *self, task_t task, void *security, uint32_t type, OSDictionary *props,
""", 1),
)

SERVICE = {
    "../mali-g610/g610_service.cpp": ("astro_service.cpp", (('"Arm Mali-G610"', '"Arm Mali-G57"', 1), DISPLAY, *OPEN, ("rk3588_hdmi::", "astro::display::", 1))),
    # The GPU draws into the panel's pictures. They become buffers like any other, for WindowServer only, and stay mapped
    "../mali-g610/g610_vm.cpp": ("astro_vm.cpp", (
        DISPLAY, *TABLES,
        ("rk3588_hdmi::", "astro::display::", 6),
        ('#include "platform_helpers.hpp"\n', '#include "platform_helpers.hpp"\n#include "astro_heap.hpp"\n#include "g610_client.hpp"\n#include "gpu_tables.hpp"\n#include "../../boot/picture.h"\n\nnamespace malum::g610 {\nvoid count_flush(uint64_t bytes, uint64_t begin) noexcept;\n}\n', 1),
        ("IOReturn create_buffer(", CREATE_PICTURE, 1),
        ("IOReturn run_pinned_submit(", CLIENT_MEMORY, 1),
        ("        cpu_cache_clean(b->cpu + offset, n);", "        { const uint64_t from = now_usec(); cpu_cache_clean(b->cpu + offset, n); g610::count_flush(n, from); }", 1),
        ("        cpu_cache_clean_inv(b->cpu + offset, n);", "        { const uint64_t from = now_usec(); cpu_cache_clean_inv(b->cpu + offset, n); g610::count_flush(n, from); }", 1),
        ("    if (!arg || (flags & ~MALUM_MALI_BO_VALID_FLAGS)) return kIOReturnBadArgument;\n", "    if (!imported && flags == kPictureFlags) return create_picture(owner, arg, out);\n    if (!arg || (flags & ~MALUM_MALI_BO_VALID_FLAGS)) return kIOReturnBadArgument;\n", 1),
        ("if (back.bytes <= (8u << 20) && v.tree.map(back_va, back.phys, back.bytes, true, false, true)) {\n            v.publish();\n            g610::changed(owner);\n", "if (back.bytes) {\n", 1),
        ("""        v.tree.remove(back_va, v.back.bytes);
        // On failure only confirmed eviction at close may return the bank.
        if (!revoke_client(owner)) return kIOReturnIOError;
""", "", 1),
        # Frames that come after this one may be on the GPU already
        ("seq && seq == v.sequence && seq > v.acquired_at && !v.picture_lost", "seq && !v.picture_lost", 1))),
    # The network disk, whose folder has the Raspberry Pi's Ethernet, too
    "../../rp1/netdisk.cpp": ("netdisk.cpp", ()),
}


# The new driver for the GPU, in kext/g57: what it calls in macOS beside Malum's list
G57 = {"NEW_MEMORY": "__ZN24IOBufferMemoryDescriptor17inTaskWithOptionsEP4taskjmm", "SET_OWNER": "__ZN18IOMemoryDescriptor12setOwnershipEP4taskij",
       "SET_PURGEABLE": "__ZN18IOMemoryDescriptor12setPurgeableEjPj", "MAP_INTO": "__ZN18IOMemoryDescriptor19createMappingInTaskEP4taskyjyy",
       "UNMAP": "__ZN11IOMemoryMap5unmapEv", "PHYSICAL_TO_VIRTUAL": "_ml_static_ptovirt", "TASK_REFERENCE": "_task_reference",
       "TASK_DEALLOCATE": "_task_deallocate", "TASK_HAS_ENTITLEMENT": "_IOTaskHasEntitlement", "SURFACE_ROOT": "_gIOSurfaceRoot",
       "SURFACE_USE": "__ZN9IOSurface19increment_use_countEv", "SURFACE_UNUSE": "__ZN9IOSurface19decrement_use_countEv",
       "NEW_FENCE": "__ZN9IOSurface11createFenceEPP7IOFencejjPFvPvS3_PS_iES3_S3_j", "END_FENCE": "__ZN7IOFence8completeEi",
       "NEW_ACCELERATOR": "__ZN13IOSurfaceRoot27generateUniqueAcceleratorIDEPv", "SURFACE_LIMITS": "__ZN13IOSurfaceRoot12updateLimitsEjjjjj",
       "SURFACE_WRITTEN": "__ZN9IOSurface19deviceUnlockSurfaceEj", "WAIT_FOR_SERVICE": "__ZN9IOService22waitForMatchingServiceEP12OSDictionaryy",
       "RANGE_OF_TASK": "__ZN18IOMemoryDescriptor16withAddressRangeEyyjP4task", "EVENT_OF_TASK": "__ZN20IOSurfaceSharedEvent14retainFromTaskEP4taskj",
       "EVENT_VALUE": "__ZNK20IOSurfaceSharedEvent17getCompletedValueEv", "EVENT_SIGNAL": "__ZN20IOSurfaceSharedEvent15signalCompletedEy",
       "EVENT_NOTIFY": "__ZN20IOSurfaceSharedEvent14notifyListenerEP28IOSurfaceSharedEventListeneryyP8OSObjectPFvS3_PS_yyE",
       "NEW_LISTENER": "__ZN28IOSurfaceSharedEventListener8listenerE22thread_call_priority_t"}


def g57_addresses(symbols: dict[str, int]) -> str:
    """Its own header, so that the old drivers' files are built from what they were built from. Also macOS's RAM: nothing else may get to the GPU"""
    lines = [f"#define G57_{name} {symbols[mangled]:#x}ULL" for name, mangled in G57.items()]
    lines.append("#define G57_RAM " + ", ".join(f"{{{first:#x}ULL, {end:#x}ULL}}" for first, end in (*pack.PIECES, (pack.MAIN_PA, pack.PANIC_PA))))
    return "/* made by build.py */\n#pragma once\n" + "\n".join(lines) + "\n"


def check_g57(folders: tuple[Path, ...]) -> None:
    """The new driver has nothing of the old one and nothing for other GPUs, also not by way of another header"""
    old = re.compile(r"(g610_|rk3588_|malum_mali|gpu_jobs|gpu_hw|gpu_tables|gpu_heap|gpu_look|astro_gpu\.|astro_jobs|astro_heap|astro_service|astro_vm)")
    todo = [(f, f.name) for f in sorted((HERE / "g57").glob("*.[ch]pp")) + sorted((HERE / "g57").glob("*.h"))]
    seen = set()
    while todo:
        file, way = todo.pop()
        if file in seen:
            continue
        seen.add(file)
        for name in re.findall(r'^\s*#\s*include\s*"([^"]+)"', file.read_text(), re.M):
            if old.search(name):
                raise SystemExit(f"build.py: kext/g57 must not have {name}: {way}")
            found = next((p for d in (file.parent, *folders) if (p := (d / name).resolve()).is_file()), None)
            if not found and name == "vma2_kpi_slots.hpp":  # only numbers, and Malum's script makes it later
                continue
            if not found:
                raise SystemExit(f"build.py: {name} is not there: {way}")
            todo.append((found, f"{way} -> {name}"))


def copy_service() -> None:
    for name, (to, changes) in (SERVICE | wifi_parts.FILES).items():
        text = (pack.MALUM / "drivers/experimental/rk3588" / name).read_text()
        for old, new, times in changes:
            if text.count(old) != times:
                raise SystemExit(f"build.py: {name} has {text.count(old)} times and not {times}: {old.strip()}")
            text = text.replace(old, new)
        (BUILD / to).write_text(text)


def main() -> None:
    BUILD.mkdir(parents=True, exist_ok=True)
    copy_service()
    (BUILD / "cyw43455_link.hpp").write_text('#include "astro_link.hpp"\n')
    symbols, _ = gen_vma2_kpi.load_symbols(WORK / "vma2_arm64.img")
    lines = [f"#define ASTRO_{name.upper()} {symbols['_' + name]:#x}ULL" for name in ("sock_socket", "sock_ioctl", "sock_close", "ifnet_allocate_extended", "ifnet_dequeue", "ifnet_start", "kernel_sysctlbyname", "kernel_debug", "vnode_open", "vnode_close", "vn_rdwr",
                                                                                     "vnode_put", "vfs_rootvnode", "vfs_context_kernel", "vfs_context_ucred", "vfs_context_proc")]
    lines += [f"#define ASTRO_{name} {symbols[of]:#x}ULL" for name, of in (  # astro_thermal.cpp
        ("PM_ROOT_DOMAIN", "__ZN9IOService15getPMRootDomainEv"), ("SYMBOL_WITH_STRING", "__ZN8OSSymbol11withCStringEPKc"),
        ("POWER_EVENT", "__ZN14IOPMrootDomain24systemPowerEventOccurredEPK8OSSymbolP8OSObject"), ("HALT", "_PEHaltRestart"),
        ("PANIC", "_panic"), ("TASK_HAS_ENTITLEMENT", "_IOTaskHasEntitlement"))]  # astro_watchdog.cpp
    lines += [f"#define ASTRO_NET_PA {pack.NET_PA:#x}ULL", f"#define ASTRO_NET_BYTES {pack.NET_BYTES:#x}u", f"#define PICTURES_PA {pack.PICTURES_PA:#x}ULL"]
    lines += [f"#define ASTRO_{name} {symbols['__ZN22IOAudioSelectorControl' + symbol]:#x}ULL" for name, symbol in  # for astro_sound.cpp
              (("OUTPUT_SELECTOR", "20createOutputSelectorEijPKcj"), ("ADD_SELECTION", "21addAvailableSelectionEiPKc"))]
    lines += [f"#define ASTRO_PS_{name} {symbols[mangled]:#x}ULL" for name, mangled in POWER_SOURCE.items()]
    raw = (WORK / "vma2_arm64.img").read_bytes()
    slots = gen_vma2_kpi.vtable_slots(raw, symbols[POWER_SOURCE["VTABLE"]])
    if len(slots) != 273 or slots[272] != symbols[POWER_SOURCE["UPDATE"]]:
        raise SystemExit("build.py: IOPMPowerSource is not as astro_battery.cpp has it")
    slots = gen_vma2_kpi.vtable_slots(raw, symbols["__ZTV9IOService"])
    lines.append(f"#define ASTRO_SLOT_CALL_PLATFORM {slots.index(symbols['__ZN9IOService20callPlatformFunctionEPK8OSSymbolbPvS3_S3_S3_'])}u")
    lines.append(f"#define ASTRO_SLOT_SET_PROPERTIES {slots.index(symbols['__ZN15IORegistryEntry13setPropertiesEP8OSObject'])}u")
    slots, own = (gen_vma2_kpi.vtable_slots(raw, symbols[f"__ZTV{name}"]) for name in ("14AppleSMCFamily", "8AppleSMC"))
    if len(slots) != 304 or len(own) != 311 or any(slots.index(symbols[f]) != own.index(symbols[f]) for f in SMC_SLOTS.values()):
        raise SystemExit("build.py: AppleSMC is not as astro_smc.cpp has it")
    lines += [f"#define ASTRO_SMC_{name} {symbols[mangled]:#x}ULL" for name, mangled in SMC_SOURCE.items()]
    lines += [f"#define ASTRO_SMC_SLOT_{name} {slots.index(symbols[mangled])}u" for name, mangled in SMC_SLOTS.items()]
    lines.append(f"#define ASTRO_SMC_FAMILY_SLOTS {len(slots)}u")
    (BUILD / "astro_addresses.h").write_text("/* made by build.py */\n#pragma once\n" + "\n".join(lines) + "\n")
    (BUILD / "g57_addresses.h").write_text(g57_addresses(symbols))
    board = board_file.Board(folder=HERE, name="Astro Slide 5G", sources=SOURCES, far_bss=("astro_jobs.cpp", "astro_usb.cpp"),
                             folders=(BUILD, pack.MALUM / "core/kext", pack.MALUM / "drivers/experimental/rk3588", pack.MALUM / "drivers/experimental/mali-g610", HERE, pack.MALUM / "drivers/bcm2712", HERE / "g57"))
    check_g57(board.folders)
    board_file.find = lambda name, experimental=False: board
    sys.argv = [sys.argv[0], "--kc-ref", str(WORK / "vma2_arm64.img"), "--kc-in", str(WORK / "vma2_arm64_e.img"),
                "--kc-out", str(BUILD / "vma2_astro.img"), "--build-dir", str(BUILD)]
    build_malum_kext.main()


if __name__ == "__main__":
    main()
