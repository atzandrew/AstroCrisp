// SPDX-License-Identifier: MIT
/* The keyboard: an AW9523B on i2c8 whose interrupt is GPIO2, for macOS a keyboard with media keys.
 *
 * Until this driver starts, the EL2 stub reads the keys for the text console (boot/keyboard.h). It hands the chip and its bus over once, and
 * takes them back only when macOS panics. */
#include "astro_keyboard.hpp"
#include "../boot/picture.h"
#include "astro_eint.hpp"
#include "astro_hid.hpp"
#include "astro_i2c.hpp"
#include "aw9523.hpp"
#include "irq_kernel.hpp"
#include "keys.hpp"

namespace astro {
using namespace malum;
namespace {

constexpr uint32_t kBus = 8u, kLine = 2u, kPower = 5u; /* GPIO5 low switches the chip off */
constexpr uint8_t kChip = 0x5bu;
constexpr uint32_t kScanMs = 10u, kMostFailures = 20u;

/* Report 1 is that of a USB keyboard, report 2 has a bit for each of Keys::kMediaUsages */
constexpr uint8_t kDescriptor[] = {
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x01,                                                 /* a keyboard */
    0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, /* the modifiers */
    0x95, 0x01, 0x75, 0x08, 0x81, 0x03, 0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00, 0xc0,
    0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x02, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, Keys::kMedia, /* consumer control */
    0x09, Keys::kMediaUsages[0], 0x09, Keys::kMediaUsages[1], 0x09, Keys::kMediaUsages[2], 0x09, Keys::kMediaUsages[3], 0x09, Keys::kMediaUsages[4],
    0x09, Keys::kMediaUsages[5], 0x09, Keys::kMediaUsages[6], 0x09, Keys::kMediaUsages[7], 0x09, Keys::kMediaUsages[8], 0x09, Keys::kMediaUsages[9],
    0x81, 0x02, 0x95, 16u - Keys::kMedia, 0x81, 0x03, 0xc0};
constexpr uint32_t kReportBytes = 1u + Keys::kReportBytes;

Hid g_keyboard{};
i2c::Bus *g_bus = nullptr;
constinit DeviceInterrupt g_line{};
constinit Matrix g_matrix{};
constinit Keys g_keys{};

struct Chip {
    bool read(uint8_t at, uint8_t &value) const noexcept { return i2c::read_register(g_bus, kChip, at, value); }
    bool write(uint8_t at, uint8_t value) const noexcept { return i2c::write_register(g_bus, kChip, at, value); }
};

uint64_t stub(uint64_t call_with) noexcept {
    register uint64_t x0 __asm__("x0") = call_with;
    __asm__ volatile("dsb sy\n\thvc %1" : "+r"(x0) : "i"(KEYS_CALL) : "memory");
    return x0;
}

void on_line(void *) {
    g_line.signal();
}

bool start_chip() noexcept {
    MmioRegion pins;
    if (!pins.map(0x10005000u, 0x1000u)) return false;
    pins.wr32(0x108, 1u << kPower);
    kpi_IOSleep(5u);
    pins.wr32(0x104, 1u << kPower);
    kpi_IOSleep(5u);
    for (uint32_t i = 0u; i < 5u; ++i) {
        if (Matrix::set_up(Chip{})) return true;
        kpi_IOSleep(10u);
    }
    return false;
}

void tell(uint64_t down) noexcept {
    uint8_t report[kReportBytes]{};
    uint16_t media = 0u;
    const Keys::New now = g_keys.look(down, report + 1, media);
    if (now.report) {
        report[0] = 1u;
        g_keyboard.send(report);
    }
    if (now.media) {
        const uint8_t bits[kReportBytes] = {2u, uint8_t(media), uint8_t(media >> 8)};
        g_keyboard.send(bits);
    }
}

/* The whole way of the interrupt, tried once without a key: a row is driven low and read like that. As an input again it is pulled up, which for
 * the chip is a change like that of a key that comes up */
void try_line() noexcept {
    const Chip chip{};
    uint8_t rows = 0u;
    bool quiet = false;
    const bool ready = Matrix::watch(chip, quiet) && chip.write(Matrix::kRowsOut, 0xfeu) && chip.write(Matrix::kRowsAreInputs, 0xfeu) && chip.read(Matrix::kRows, rows);
    const bool rest = eint::level(kLine);
    const uint32_t before = g_line.ticket();
    eint::arm(kLine);
    const bool early = g_line.sleep(before, 2000u);
    const bool changed = chip.write(Matrix::kRowsAreInputs, 0xffu);
    kpi_IODelay(100u);
    const bool low = !eint::level(kLine), came = early || g_line.sleep(before, 5000u);
    uint8_t now = 0u;
    const bool read = chip.read(Matrix::kRows, now) && chip.write(Matrix::kRowsOut, 0xffu);
    kpi_IODelay(100u);
    const i2c::Counts n = i2c::counts(g_bus);
    klog("[ASTRO-KEYS] the line%s: %s before (rows %x), %s at the change, interrupt %s, %s after it is read (rows %x); i2c8: %llu transfers, %llu failed, %llu interrupts%s\n",
         ready && changed && read ? "" : ", the chip did not answer", rest ? "high" : "LOW", rows, low ? "low" : "HIGH", early ? "TOO EARLY" : came ? "came" : "did NOT come",
         eint::level(kLine) ? "high" : "LOW", now, n.transfers, n.failed, n.interrupts, n.polling ? ", POLLING" : "");
}

void worker(void *) {
    uint32_t failures = 0u;
    try_line();
    for (;;) {
        const uint32_t before = g_line.ticket();
        const Matrix::Look look = g_matrix.look(Chip{});
        bool quiet = false, good = look != Matrix::Look::no_answer;
        if (look == Matrix::Look::good) {
            tell(g_matrix.down);
            if (!g_matrix.down) good = Matrix::watch(Chip{}, quiet);
        }
        if (good) {
            failures = 0u;
            if (quiet) {
                eint::arm(kLine);
                while (g_line.ticket() == before)
                    (void)g_line.sleep(before, 0xffffffffu);
                continue;
            }
        } else if (++failures == kMostFailures) {
            klog("[ASTRO-KEYS] the chip does not answer: starting it again\n");
            g_matrix.down = 0u;
            tell(0u);
        }
        if (failures >= kMostFailures) {
            kpi_IOSleep(1000u);
            if (start_chip()) klog("[ASTRO-KEYS] the chip is back\n"), failures = 0u;
        } else kpi_IOSleep(kScanMs);
    }
}

} // namespace

bool start_keyboard() noexcept {
    int enable = 0;
    if (!kpi_PE_parse_boot_argn("astro_keys", &enable, sizeof(enable)) || enable != 1) return false;
    IORegistryEntry *const entry = kpi_IOBSDRegistryEntryForDeviceTree("/arm-io/i2c8"); /* only where the hardware is */
    if (!entry) return false;
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(entry));
    const auto off = [](const char *why) noexcept {
        klog("[ASTRO-KEYS] no keyboard: %s\n", why);
        return true; /* it is not the stub's any more */
    };
    if (!stub(KEYS_TAKE)) return off("the EL2 stub does not hand it over"), false;
    if (!(g_bus = i2c::open(kBus))) return off("no bus");
    if (!start_chip()) return off("the chip does not answer");
    if (!g_line.enable() || !eint::attach(kLine, eint::Trigger::low, on_line, nullptr)) return off("no interrupt");
    if (!g_keyboard.publish({"AstroKeyboard", "Astro Slide keyboard", 0x27c6u, 0x9523u, 6u, kDescriptor, sizeof(kDescriptor), kReportBytes})) return off("macOS does not take it");
    if (!kpi_IOCreateThread(worker, nullptr)) return off("no thread");
    klog("[ASTRO-KEYS] macOS has the keyboard, with its own interrupt\n");
    return true;
}

} // namespace astro
