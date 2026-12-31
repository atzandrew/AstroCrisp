// SPDX-License-Identifier: MIT
/* The Astro's Wi-Fi for macOS: astro_consys.cpp starts the chip, astro_connac.cpp has the language of its Wi-Fi, this is the kernel around
 * them.
 *
 * Firmware and the unit's own data are not ours to give: they come from files on macOS's disk, kFolder. The driver writes nothing into the
 * PMIC, so the chip's supplies have to be on: they are as Linux has left them. */
#include "astro_wlan.hpp"
#include "astro_addresses.h"
#include "astro_connac.hpp"
#include "astro_consys.hpp"
#include "irq_kernel.hpp"
#include "wifi_native_registry.hpp"
#include "vma2_kpi.hpp"

using namespace malum;

namespace astro {
namespace {

constexpr uint32_t kFirmwareRoom = 1u << 20;
#define FOLDER "/Library/Application Support/AstroCrisp/wifi/"
constexpr const char *kFirmware = FOLDER "WIFI_RAM_CODE_soc2_0_3b_1.bin", *kOwnData = FOLDER "WIFI", *kPatch = FOLDER "soc2_0_patch_mcu_3b_1_hdr.bin";
constexpr const char *kPrograms[] = {FOLDER "soc2_0_ram_mcu_3b_1_hdr.bin", FOLDER "soc2_0_ram_bt_3b_1_hdr.bin", FOLDER "soc2_0_ram_wifi_3b_1_hdr.bin"};

uint32_t g_mode = 0u;

/* Before there is a root, a look for a file would end in a panic */
bool has_root() noexcept {
    void *root = reinterpret_cast<void *(*)()>(ASTRO_VFS_ROOTVNODE)();
    if (root) (void)reinterpret_cast<int (*)(void *)>(ASTRO_VNODE_PUT)(root);
    return root != nullptr;
}

/* A whole file, or 0 */
uint32_t load(const char *path, void *to, uint32_t room, int &error) noexcept {
    const auto context = reinterpret_cast<void *(*)()>(ASTRO_VFS_CONTEXT_KERNEL)();
    const auto cred = reinterpret_cast<void *(*)(void *)>(ASTRO_VFS_CONTEXT_UCRED)(context);
    const auto proc = reinterpret_cast<void *(*)(void *)>(ASTRO_VFS_CONTEXT_PROC)(context);
    const auto open = reinterpret_cast<int (*)(const char *, int, int, int, void **, void *)>(ASTRO_VNODE_OPEN);
    const auto close = reinterpret_cast<int (*)(void *, int, void *)>(ASTRO_VNODE_CLOSE);
    const auto move = reinterpret_cast<int (*)(int, void *, void *, int, int64_t, int, int, void *, int *, void *)>(ASTRO_VN_RDWR);
    constexpr int kRead = 1, kUioRead = 0, kKernelSpace = 2;
    void *file = nullptr;
    error = open(path, kRead, 0, 0, &file, context);
    if (error) return 0u;
    int left = 0;
    error = move(kUioRead, file, to, int(room), 0, kKernelSpace, 0, cred, &left, proc);
    (void)close(file, kRead, context);
    return error || left <= 0 ? 0u : room - uint32_t(left); /* a full buffer would be a file that is too long */
}

void show(const connac::Event &e) noexcept {
    klog("[ASTRO-WLAN] event %x/%x, answer to %u, %u bytes\n", e.id, e.ext, e.seq, e.length);
}

void wait_us(uint32_t us) {
    us < 1000u ? kpi_IODelay(us) : kpi_IOSleep(us / 1000u);
}
void print(const char *f, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e) {
    klog(f, a, b, c, d, e);
}

template <typename T, typename H> T *create(const H &host) noexcept {
    void *room = kpi_IOMallocData(sizeof(T));
    return room ? new (room) T(host) : nullptr;
}

DeviceInterrupt g_interrupt;
uint32_t ticket() {
    return g_interrupt.ticket();
}
void sleep(uint32_t from, uint32_t us) {
    (void)g_interrupt.sleep(from, us);
}
void wake() {
    g_interrupt.signal();
}
void on_interrupt(OSObject *, void *wifi, IOService *, int) {
    static_cast<connac::Wifi *>(wifi)->quiet();
    g_interrupt.signal();
}

/* All of a file, into memory of its own */
connac::Code program(const char *path) noexcept {
    auto *data = static_cast<uint8_t *>(kpi_IOMallocData(kFirmwareRoom));
    int error = 0;
    const uint32_t bytes = data ? load(path, data, kFirmwareRoom, error) : 0u;
    if (!bytes) klog("[ASTRO-WLAN] cannot read %s: %d\n", path, error);
    return {data, bytes};
}

/* All that a start needs stays in memory: the disk may be out of reach when the chip has to be started again */
struct Chip {
    connac::Consys *consys;
    connac::Wifi *wifi;
    connac::Code image, programs[3], patch;
    const uint8_t *own;
    IOService *interrupt;
} g_chip{};

/* The first time, and whenever the firmware is stuck */
bool start_chip() {
    Chip &c = g_chip;
    const uint64_t t = now_usec();
    if (c.interrupt) {
        if (g_mode != 3u) return klog("[ASTRO-WLAN] no new start: that needs astro_wifi=3\n"), false;
        /* Its handler reads the chip, which hangs the bus while the chip is off. This waits for one that runs */
        if (kpi_IOService_disableInterrupt(c.interrupt, 0) != kIOReturnSuccess) return false;
    }
    if (g_mode == 3u) {
        if (!c.consys->start(c.programs, c.patch)) return false;
        klog("[ASTRO-WLAN] the chip is ready after %u ms\n", uint32_t((now_usec() - t) / 1000u));
    }
    c.wifi->quiet();
    if (c.interrupt ? kpi_IOService_enableInterrupt(c.interrupt, 0) != kIOReturnSuccess : !(c.interrupt = take_interrupt("/arm-io/connac", 0, on_interrupt, c.wifi)))
        return klog("[ASTRO-WLAN] no Wi-Fi: no interrupt\n"), false;
    if (!c.wifi->start(c.image.data, c.image.length)) return false;
    klog("[ASTRO-WLAN] the firmware runs after %u ms\n", uint32_t((now_usec() - t) / 1000u));
    connac::Event e{};
    if (c.wifi->answer(c.wifi->command(0x8Au, 0u, nullptr, 0u), e, 2000000u)) show(e);
    return c.wifi->configure(c.own);
}

void worker(void *) {
    const uintptr_t chip = kpi_ml_io_map(connac::kChipPa, connac::kChipBytes), emi = kpi_ml_io_map(connac::kEmiPa, connac::kEmiBytes),
                    dma = kpi_ml_io_map(connac::kDmaPa, connac::kDmaBytes);
    const connac::ConsysHost consys_host{kpi_ml_io_map(0x10001000ull, 0x1000u), kpi_ml_io_map(0x10006000ull, 0x1000u), kpi_ml_io_map(0x10007000ull, 0x1000u),
                                         kpi_ml_io_map(0x10005000ull, 0x1000u), kpi_ml_io_map(0x11EA0000ull, 0x1000u), kpi_ml_io_map(0x10003000ull, 0x1000u),
                                         kpi_ml_io_map(0x1024C000ull, 0x1000u), kpi_ml_io_map(0x1100C000ull, 0x1000u), chip, emi, wait_us, print};
    auto *consys = create<connac::Consys>(consys_host);
    auto *wifi = create<connac::Wifi>(connac::Host{chip, emi, dma, wait_us, ticket, sleep, print});
    auto *image = static_cast<uint8_t *>(kpi_IOMallocData(kFirmwareRoom)), *own = static_cast<uint8_t *>(kpi_IOMallocData(4096u));
    if (!consys || !wifi || !image || !own) return;
    if (consys->powered()) {
        klog("[ASTRO-WLAN] the chip has power: id %x %x, version %x\n", wifi->read(0x2000u), wifi->read(0x2004u), wifi->read(0xB1010u));
        wifi->status();
    } else {
        klog("[ASTRO-WLAN] the chip is off\n");
        if (g_mode == 2u) return;
    }
    if (g_mode != 2u && g_mode != 3u) return;

    /* Lines that Linux has left in the caches for the memory that the chip and we use uncached */
    for (uintptr_t at = dma; at < dma + connac::kDmaBytes; at += 64u) __asm__ volatile("dc civac, %0" : : "r"(at) : "memory");
    __asm__ volatile("dsb sy" : : : "memory");
    if (!g_interrupt.enable()) return;

    /* The disk with the files is there some time after the root */
    uint32_t bytes = 0u, own_bytes = 0u;
    int error = 0;
    for (uint32_t n = 0; n < 120u && !bytes; ++n) {
        kpi_IOSleep(1000u);
        if (has_root()) bytes = load(kFirmware, image, kFirmwareRoom, error);
    }
    if (bytes) own_bytes = load(kOwnData, own, 4096u, error);
    if (!bytes || own_bytes < connac::kOwnDataBytes) {
        klog("[ASTRO-WLAN] no Wi-Fi: %u bytes of firmware, %u of the unit's data, error %d\n", bytes, own_bytes, error);
        return;
    }
    if (consys->powered()) consys->look();
    g_chip = {consys, wifi, {image, bytes}, {}, {}, own, nullptr};
    if (g_mode == 3u)
        for (uint32_t i = 0; i < 4u; ++i)
            if (!((i < 3u ? g_chip.programs[i] : g_chip.patch) = program(i < 3u ? kPrograms[i] : kPatch)).length) return;
    if (!start_chip()) return;
    /* From here on macOS decides: astro_link.cpp between its Wi-Fi classes and the chip */
    uint32_t test = 0u; /* only for a test: after so many seconds the firmware stops behind the driver's back */
    (void)kpi_PE_parse_boot_argn("astro_wifi_test_stop", &test, sizeof(test));
    wifi_native::g_radio = {wifi, ticket, wake, start_chip, test ? now_usec() + 1000000ull * test : 0u};
    if (!wifi_native::native::start_native_station(own + connac::kOwnMac)) klog("[ASTRO-WLAN] no Wi-Fi: macOS does not take it\n");
}

} // namespace

bool start_wlan() noexcept {
    if (!kpi_PE_parse_boot_argn("astro_wifi", &g_mode, sizeof(g_mode)) || !g_mode) return false;
    return kpi_IOCreateThread(worker, nullptr) != nullptr;
}

} // namespace astro
