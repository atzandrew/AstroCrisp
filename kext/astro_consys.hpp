// SPDX-License-Identifier: MIT
/* CONSYS, the MT6873's part for Wi-Fi, Bluetooth, GPS and FM: a processor of its own behind a power domain. This takes it from "off" to a
 * chip that astro_connac can load the Wi-Fi firmware into: power domain, reset, clocks, the code it runs from RAM, and then, over a serial
 * port of its own (BTIF), the patch of its ROM and the calibration of the radio.
 *
 * It does not touch the PMIC: the chip's supplies (VCN13, VCN18, VCN33_1, VCN33_2) have to be on. */
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace astro::connac {

struct ConsysHost {
    uintptr_t infra, spm, watchdog, pins, drive, peri, ccif, btif; /* 0x10001000, 0x10006000, 0x10007000, 0x10005000, 0x11EA0000, 0x10003000, 0x1024C000, 0x1100C000 */
    uintptr_t chip, emi;                                           /* as astro_connac's */
    void (*wait_us)(uint32_t us);
    void (*print)(const char *format, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e);
    void log(const char *format, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0, uint32_t e = 0) const { print(format, a, b, c, d, e); }
};

/* A file of MediaTek's: a head, with the address it belongs to, and the code */
struct Code {
    const uint8_t *data;
    uint32_t length;
};

class Consys {
  public:
    explicit Consys(const ConsysHost &host) : h(host) {}
    static void *operator new(size_t, void *room) noexcept { return room; }
    /* Whether the chip has power and is out of reset. Reads only, and nothing in the chip: that would hang the bus if it is off */
    bool powered() const noexcept;
    /* What the chip's processor and the port to it (BTIF) look like. Needs powered() */
    void state(const char *when) const noexcept;
    /* The same as somebody before us left it: the port's clock may be off, then it is on for as long as this looks */
    void look() const noexcept;
    /* Off and on again, then everything up to the calibrated radio. programs: for its RAM (mcu, bt, wifi), patch: for its ROM */
    bool start(const Code (&programs)[3], const Code &patch) noexcept;

  private:
    const ConsysHost h;
    uint8_t rx[1200];
    uint32_t have = 0;       /* bytes in rx */
    uint32_t waited = 0;     /* microseconds that port_write() has waited */
    uint8_t sent = 0, seen = 7; /* the packets' numbers: our next, the chip's last */
    bool checked = false;    /* packets have numbers, sums and answers: once the patch runs */

    static uint32_t get(uintptr_t at) noexcept { return *reinterpret_cast<volatile uint32_t *>(at); }
    static void put(uintptr_t at, uint32_t value) noexcept {
        __asm__ volatile("dsb sy" ::: "memory");
        *reinterpret_cast<volatile uint32_t *>(at) = value;
    }
    static void change(uintptr_t at, uint32_t clear, uint32_t set) noexcept { put(at, (get(at) & ~clear) | set); }
    bool poll(uintptr_t at, uint32_t mask, uint32_t value, uint32_t us) const noexcept;
    bool power_off() noexcept;
    bool power_on() noexcept;
    bool load(const Code &code) noexcept;
    void radio_front() noexcept;
    void port_open() noexcept;
    bool hello() noexcept;
    bool port_write(const uint8_t *data, uint32_t length) noexcept;
    bool port_read(uint32_t length, uint32_t us) noexcept;
    bool packet(const uint8_t *data, uint32_t length) noexcept;
    bool ask(const uint8_t *question, uint32_t length, const uint8_t *expect, uint32_t expect_length, uint32_t us) noexcept;
    bool patch_rom(const Code &patch) noexcept;
    bool set_up() noexcept;
};

} // namespace astro::connac
