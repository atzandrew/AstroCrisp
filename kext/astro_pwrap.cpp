// SPDX-License-Identifier: MIT
/* The way to the PMIC: MediaTek's PMIC wrapper at 0x10026000. It has a channel for each part of the chip that talks to the PMIC (the
 * processor, the modem, the power manager), and it is the wrapper that puts them in order. The processor's is number 2, and what this
 * lock keeps apart are only macOS's own threads.
 *
 * The boot loader has set the wrapper up, and nobody changes that. The registers and the order of things are described in Linux's
 * mtk-pmic-wrap.c (MT6873, with an arbiter); this is another implementation. */
#include "astro_pwrap.hpp"
#include "pmic_writes.hpp"
#include "platform_helpers.hpp"
#include "vma2_kpi.hpp"

using namespace malum;

namespace astro::pmic {
namespace {

constexpr uint32_t kInitDone = 0x000u, kCommand = 0xc80u, kDataOut = 0xc84u, kData = 0xc94u, kTaken = 0xca4u, kState = 0xca8u;
constexpr uint32_t kReady = 1u << 15;
constexpr uint32_t kIdle = 0u, kHasData = 6u;
constexpr uint32_t kClocks = 3u; /* the wrapper's timer and the processor's side of it */
constexpr uint32_t kLastRegister = 0x3ffeu, kChip = 0x8u, kMt6359p = 0x5930u;
constexpr uint32_t kPowerKeyReset = 0xa12u, kPowerKeyResets = 0x21e0u; /* holding the power key for 10 s resets the board */
constexpr uint64_t kLongestUs = 10000u;

enum : uint32_t { untried, starting, ready, absent };
uint32_t g_state = untried;
uintptr_t g_base = 0u;
IOLock *g_lock = nullptr;

volatile uint32_t &reg(uint32_t offset) noexcept {
    return *reinterpret_cast<volatile uint32_t *>(g_base + offset);
}

/* Bits 1 to 3. In wrappers without an arbiter they are elsewhere */
uint32_t state() noexcept {
    return reg(kState) >> 1 & 7u;
}

bool wait_for(uint32_t wanted) noexcept {
    return platform::wait_us_until(kLongestUs, 1u, [wanted] { return state() == wanted; });
}

/* With the lock. The command is the address; bit 29 would make it a write, and an address never has it */
bool transfer(uint32_t address, uint16_t &value) noexcept {
    if (!wait_for(kIdle)) {
        if (state() == kHasData) reg(kTaken) = 1u; /* somebody's answer that nobody took */
        if (!wait_for(kIdle)) return false;
    }
    reg(kCommand) = address;
    if (!wait_for(kHasData)) return false;
    value = uint16_t(reg(kData));
    reg(kTaken) = 1u;
    return true;
}

/* The gate for all writes to the PMIC. The user has opened it for those of pmic_writes.hpp and for nothing else */
constexpr bool kMayMeasure = true;
constexpr uint32_t kWrite = 1u << 29;
bool g_stopped = false; /* something was not as it has to be: no more writes until the next start. With the lock */

/* The only place that writes, apart from switch_off(). With the lock */
bool write(uint32_t address, uint32_t value) noexcept {
    if constexpr (!kMayMeasure) return false;
    if (!wait_for(kIdle)) return false;
    if (!may_write(address, value)) return false;
    reg(kDataOut) = value;
    reg(kCommand) = kWrite | address;
    return wait_for(kIdle);
}

/* The register has to be 0 before, as the write replaces all of it. If it is not, the request there is somebody else's, and `asked` stays false:
 * then there is nothing to take back. A write that failed may have arrived all the same, so that counts as asked */
bool ask(const Write &what, bool &asked) noexcept {
    uint16_t before = 0xffffu;
    if (!transfer(what.address, before) || before != 0u) return false;
    asked = true;
    return write(what.address, what.value);
}
bool take_back(const Write &what) noexcept {
    uint16_t after = 0xffffu;
    return write(what.address, 0u) && transfer(what.address, after) && after == 0u;
}

bool still_resets() noexcept {
    uint16_t value = 0u;
    return transfer(kPowerKeyReset, value) && value == kPowerKeyResets;
}

/* Bit 15 says that the converter has done it. With the lock */
bool wait_for_converter(uint32_t address, uint16_t &value) noexcept {
    for (uint32_t ms = 0u; ms < 32u; ++ms) {
        kpi_IOSleep(1u);
        if (!transfer(address, value)) return false;
        if (value & 0x8000u) return true;
    }
    return false;
}

bool find() noexcept {
    const uintptr_t infra = kpi_ml_io_map(0x10001000u, 0x1000u);
    if (!infra || *reinterpret_cast<volatile uint32_t *>(infra + 0x90u) & kClocks) { /* without them an access never ends */
        klog("[ASTRO-PMIC] the wrapper has no clock\n");
        return false;
    }
    g_base = kpi_ml_io_map(0x10026000u, 0x1000u);
    g_lock = kpi_IOLockAlloc();
    if (!g_base || !g_lock) return false;
    if (!(reg(kInitDone) & 1u) || !(reg(kState) & kReady)) {
        klog("[ASTRO-PMIC] the boot loader has not set the wrapper up: %x %x\n", uint32_t(reg(kInitDone)), uint32_t(reg(kState)));
        return false;
    }
    uint16_t chip = 0u;
    const bool answered = transfer(kChip, chip);
    klog("[ASTRO-PMIC] chip %x, state %x%s\n", uint32_t(chip), uint32_t(reg(kState)), !answered ? ": no answer" : chip == kMt6359p ? ", an MT6359P" : ": not the one this is for");
    if (!answered || chip != kMt6359p) return false;
    uint16_t reset = 0u;
    if (!transfer(kPowerKeyReset, reset) || reset != kPowerKeyResets) klog("[ASTRO-PMIC] careful: the power key may not reset the board, %x\n", uint32_t(reset));
    else klog("[ASTRO-PMIC] the power key resets the board, as it should: %x\n", uint32_t(reset));
    return true;
}

} // namespace

bool start() noexcept {
    uint32_t expected = untried;
    if (__atomic_compare_exchange_n(&g_state, &expected, uint32_t(starting), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        __atomic_store_n(&g_state, find() ? uint32_t(ready) : uint32_t(absent), __ATOMIC_RELEASE);
    while (__atomic_load_n(&g_state, __ATOMIC_ACQUIRE) == starting)
        kpi_IOSleep(1u);
    return __atomic_load_n(&g_state, __ATOMIC_ACQUIRE) == ready;
}

bool read(uint32_t address, uint16_t &value) noexcept {
    if (address & 1u || address > kLastRegister || !start()) return false;
    const platform::ScopedIoLock guard(g_lock);
    return transfer(address, value);
}

bool may_measure() noexcept {
    return kMayMeasure;
}

/* The lock is kept: nobody else is to ask for anything any more */
void switch_off() noexcept {
    if (!start()) return;
    kpi_IOLockLock(g_lock);
    uint16_t before = 0u;
    if (!transfer(kPowerHold, before) || !may_let_go(kPowerHold, before, 0u) || !wait_for(kIdle)) return klog("[ASTRO-PMIC] cannot switch off: %x\n", uint32_t(before));
    klog("[ASTRO-PMIC] switching off\n");
    reg(kDataOut) = 0u;
    reg(kCommand) = kWrite | kPowerHold;
    kpi_IOSleep(1100u);
    klog("[ASTRO-PMIC] still has power\n");
}

/* Voltage and current are from the same moment. The converter has 1.8 V, of which it sees 2/7 of the battery's voltage in 15 bits and 2/5 of
 * the thermistor's in 12; the current is the voltage at 5 milliohms, 100 mV for 15 bits and a sign */
bool measure_battery(BatteryReading &reading) noexcept {
    if (!kMayMeasure || !start()) return false;
    const platform::ScopedIoLock guard(g_lock);
    if (g_stopped) return false;
    uint16_t done = 0u, voltage = 0u, current = 0u, thermistor = 0u;
    const char *wrong = nullptr;
    const auto need = [&wrong](bool good, const char *what) noexcept {
        if (!good && !wrong) wrong = what;
    };
    need(still_resets(), "the power key's reset, before");
    if (!wrong) {
        bool asked = false;
        need(ask(kAskBattery, asked) && wait_for_converter(0x120au, done), "the battery's request");
        if (asked) need(take_back(kAskBattery), "the battery's request, taken back"); /* also if there is no answer */
        kpi_IODelay(150u);
        need(transfer(0x120eu, voltage) && transfer(0xd88u, current), "the battery's answer");
    }
    if (!wrong) {
        bool asked = false;
        need(ask(kAskThermistor, asked) && wait_for_converter(0x108eu, thermistor), "the thermistor's request");
        if (asked) need(take_back(kAskThermistor), "the thermistor's request, taken back");
    }
    need(still_resets(), "the power key's reset, after");
    if (wrong) {
        g_stopped = true;
        klog("[ASTRO-PMIC] no more measurements: %s\n", wrong);
        return false;
    }
    reading.millivolts = int32_t((voltage & 0x7fffu) * 1800u * 7u / 2u / 32768u);
    reading.milliamperes = int32_t(int64_t(int16_t(current)) * 100000 / (32768 * 5));
    reading.thermistor_millivolts = int32_t((thermistor & 0xfffu) * 1800u * 5u / 2u / 4096u);
    return true;
}

} // namespace astro::pmic
