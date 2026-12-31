// SPDX-License-Identifier: MIT
/* The I2C controllers, for the drivers of the chips behind them. Every transfer has the controller for itself and sleeps until the controller's
 * interrupt: only for threads, and with no spin lock held. */
#pragma once
#include "i2c_mtk.hpp"

namespace astro::i2c {

class Bus;

/* Controller 0 (touchscreen), 5 (MT6360) or 8 (keyboard), at 400 kHz. Null where it is not there, as in QEMU. The first call switches its clock on
 * and resets the controller, later ones get the same bus: for a thread, not for astro_entry.cpp's start functions themselves */
Bus *open(uint32_t number) noexcept;

/* Writes up to 8 bytes, which begin with the register of the chip, and then reads up to 8 without a stop in between. No bytes to read: only a write */
Result transfer(Bus *bus, uint8_t device, const uint8_t *out, uint32_t out_bytes, uint8_t *in = nullptr, uint32_t in_bytes = 0u) noexcept;

/* For the many chips whose registers have one byte of address */
inline bool read_register(Bus *bus, uint8_t device, uint8_t at, uint8_t &value) noexcept {
    return transfer(bus, device, &at, 1u, &value, 1u) == Result::good;
}
inline bool write_register(Bus *bus, uint8_t device, uint8_t at, uint8_t value) noexcept {
    const uint8_t out[] = {at, value};
    return transfer(bus, device, out, 2u) == Result::good;
}

struct Counts {
    uint64_t transfers, failed, interrupts;
    bool polling; /* its interrupt does not come, so each transfer keeps a core busy */
};
Counts counts(const Bus *bus) noexcept;

} // namespace astro::i2c
