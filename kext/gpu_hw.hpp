// SPDX-License-Identifier: MIT
/* The Mali-G57's registers: start, and one job at a time on a job slot. No macOS in here, so gpu_test.cpp can run it against
 * a model. Page tables and address spaces are Malum's for the Mali-G610 (g610_tables.hpp, g610_as.hpp): both GPUs have the
 * same ones. What differs is the job manager, which the G610 has firmware for.
 *
 * Job descriptors: Mesa's src/panfrost/genxml/v9.xml (MIT). */
#pragma once
#include "g610_as.hpp"
#include "g610_tables.hpp"

namespace astro::gpu {
using malum::g610::Features;

enum class Result { Ok, WrongGpu, NoReset, NoCache, NoTiler, NoShaders, Busy, Failed, TimedOut };

/* A page of the tiler's memory that a job waits for: no such thing, there since, or new */
enum class More { No, There, New };

inline constexpr uint32_t kProduct = 0x9093u, kCores = 0x50005u; /* four cores; Linux has the same mask */
inline constexpr uint32_t kResetDone = 1u << 8;
/* Errata TTRX-2968 and TTRX-3162: Linux sets this for the G57. A reset clears it */
inline constexpr uint32_t kShaderConfig = 0xf04u, kVarAlgorithm = 1u << 29;
inline constexpr uint32_t kComputeSlot = 1u, kStart = 1u, kHardStop = 3u;
inline constexpr uint32_t kDone = 1u; /* a job's exception status */

inline constexpr uint32_t slot(uint32_t n, uint32_t reg) noexcept {
    return 0x1800u + n * 0x80u + reg;
}

template <class Region, class Delay> bool wait(Region &r, uint32_t reg, uint32_t bits, Delay delay_us) noexcept {
    for (unsigned i = 0u; i < 2000u; ++i) {
        if ((r.rd32(reg) & bits) == bits) return true;
        delay_us(10);
    }
    return false;
}

/* With no interrupt on and nothing running. The supply, the clock and the power domains have to be on. */
template <class Region, class Delay> Result start(Region &r, Features &f, Delay delay_us) noexcept {
    f = {r.rd32(0x0), 0u, r.rd32(0x14), r.rd32(0x18), r.rd32(0x100) | uint64_t{r.rd32(0x104)} << 32};
    if (f.id >> 16 != kProduct || f.shaders != kCores || r.rd32(0x120) != 1u) return Result::WrongGpu;
    malum::g610::mask_all(r);
    r.wr32(0x24, kResetDone);
    r.wr32(0x30, 1u); /* soft reset: lets what is on the bus end */
    if (!wait(r, 0x20, kResetDone, delay_us)) {
        r.wr32(0x30, 2u); /* hard reset, for a GPU that cannot do that any more */
        if (!wait(r, 0x20, kResetDone, delay_us)) return Result::NoReset;
    }
    malum::g610::mask_all(r);
    r.wr32(0xf00, 15u << 16); /* vertices of a group, as Linux has it for this GPU */
    r.wr32(kShaderConfig, kVarAlgorithm);
    for (uint32_t base : malum::g610::irq_base)
        r.wr32(base + malum::g610::clear, ~0u);
    r.wr32(0x304, 31u); /* no coherency with the CPU's caches */
    r.wr32(0x1a0, 1u);
    if (!wait(r, 0x160, 1u, delay_us)) return Result::NoCache;
    r.wr32(0x180, kCores);
    r.wr32(0x190, 1u);
    if (!wait(r, 0x140, kCores, delay_us)) return Result::NoShaders;
    if (!wait(r, 0x150, 1u, delay_us)) return Result::NoTiler;
    return Result::Ok;
}

/* The other way, before its power goes: shaders, tiler, L2, each with its own wait, as in Linux. No interrupt on, and nothing running. The caches are
 * empty: every job ends with that. */
template <class Region, class Delay> bool stop(Region &r, Delay delay_us) noexcept {
    constexpr struct { uint32_t reg, parts; } kOrder[] = {{0x140, kCores}, {0x150, 1u}, {0x160, 1u}}; /* ready; off is 0x80 behind it, and in between 0xc0 */
    for (const auto &o : kOrder) {
        r.wr32(o.reg + 0x80, o.parts);
        for (unsigned i = 0u; r.rd32(o.reg) & o.parts || r.rd32(o.reg + 0xc0) & o.parts; ++i) {
            if (i == 2000u) return false;
            delay_us(1);
        }
    }
    return true;
}

/* A job that writes 64 bits to an address. The words are those of a "Write Value Job". */
inline void write_value_job(volatile uint32_t *job, uint64_t to, uint64_t value) noexcept {
    for (unsigned i = 0u; i < 32u; ++i)
        job[i] = 0u;
    job[4] = 2u << 1 | 1u << 16; /* type, index */
    job[8] = uint32_t(to);
    job[9] = uint32_t(to >> 32);
    job[10] = 7u; /* 64 bits, as given */
    job[12] = uint32_t(value);
    job[13] = uint32_t(value >> 32);
}

/* Starts the chain at `head`. False if the slot still has one. */
template <class Region> bool begin(Region &r, uint32_t n, uint32_t space, uint64_t head) noexcept {
    if (r.rd32(slot(n, 0x60))) return false;
    r.wr32(0x1004, 0x10001u << n);
    r.wr32(slot(n, 0x40), uint32_t(head));
    r.wr32(slot(n, 0x44), uint32_t(head >> 32));
    r.wr32(slot(n, 0x50), kCores);
    r.wr32(slot(n, 0x54), 0u);
    r.wr32(slot(n, 0x58), space | 3u << 8 | 3u << 12 | 8u << 16); /* clean and drop the caches before and after */
    r.wr32(slot(n, 0x60), kStart);
    return true;
}

/* What has become of it. A job that reaches for a page that is not there waits for it for ever, so that counts as failed. */
template <class Region> Result look(Region &r, uint32_t n, uint32_t space) noexcept {
    const uint32_t raw = r.rd32(0x1000);
    if (raw & 0x10000u << n) return Result::Failed;
    if (raw & 1u << n) return Result::Ok;
    if (r.rd32(0x2000) & 0x10001u << space || r.rd32(0x20) & malum::g610::faults) return Result::Failed;
    return Result::Busy;
}

/* There are new pages: the GPU forgets what it knows of the tables, and an access that has waited is made again. Its caches stay as they
 * are, because a job is running. */
template <class Region, class Delay> bool look_again(Region &r, uint32_t space, Delay delay_us) noexcept {
    const uint32_t as = 0x2400u + space * 64u;
    const auto idle = [&] {
        for (unsigned i = 0u; i < 100000u; ++i) { /* it may take long while the GPU is busy */
            if (!(r.rd32(as + 0x28) & 1u)) return true;
            delay_us(1);
        }
        return false;
    };
    if (!idle()) return false;
    r.wr32(as + 0x10, 63u); /* all addresses */
    r.wr32(as + 0x14, 0u);
    r.wr32(as + 0x18, 2u); /* lock */
    if (!idle()) return false;
    r.wr32(as + 0x18, 4u); /* flush the tables, and unlock */
    return idle();
}

/* One job, and waits for its end by looking. After Failed and TimedOut, the GPU needs start() again. */
template <class Region, class Delay>
Result run(Region &r, uint32_t n, uint32_t space, uint64_t head, uint32_t limit_us, Delay delay_us) noexcept {
    if (!begin(r, n, space, head)) return Result::Busy;
    for (uint32_t us = 0u; us < limit_us; us += 10u) {
        if (const auto now = look(r, n, space); now != Result::Busy) {
            r.wr32(0x1004, 0x10001u << n);
            return now;
        }
        delay_us(10);
    }
    r.wr32(slot(n, 0x20), kHardStop);
    return Result::TimedOut;
}

} // namespace astro::gpu
