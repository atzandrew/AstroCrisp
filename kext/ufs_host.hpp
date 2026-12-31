// SPDX-License-Identifier: MIT
#pragma once
/* A UFS host controller (JEDEC UFSHCI 2.x) that is already running, with one list of commands. No kernel in here: ufs_test.cpp has it work
 * with a model and with QEMU's controller.
 *
 * take_over() changes nothing about the link or the storage. It never starts, resets or tunes them, so it cannot bring them back either:
 * after a fault stop() switches the controller off until the next start of the board. */
#include "ufs_command.hpp"

namespace astro::ufs {

enum Reg : uint32_t {
    kCapabilities = 0x00, kVersion = 0x08, kIdleTimer = 0x18, kStatus = 0x20, kEnable = 0x24, kHostStatus = 0x30, kHostEnable = 0x34,
    kLinkErrors = 0x38, /* to 0x48: five registers, and reading empties them */
    kListLow = 0x50, kListHigh = 0x54, kDoorbell = 0x58, kListRun = 0x60, kTaskDoorbell = 0x78, kTaskRun = 0x80
};
/* The registers that are ever written. Not among them: the commands for the link (0x90) and the doorbell of task management */
constexpr bool may_write(uint32_t reg, uint32_t value) noexcept {
    switch (reg) {
    case kStatus: case kEnable: case kListLow: case kListHigh: case kDoorbell: case kListRun: return true;
    case kTaskRun: case kHostEnable: return value == 0; /* only off */
    case kIdleTimer: return value < 6u << 10; /* a time and one of its six units; 0 is off */
    default: return false;
    }
}

/* Interrupts */
inline constexpr uint32_t kDone = 1u << 0, kLinkError = 1u << 2, kLinkLost = 1u << 8, kStorageFatal = 1u << 11, kUtpError = 1u << 12, kHostFatal = 1u << 16, kBusFatal = 1u << 17;
inline constexpr uint32_t kFatal = kLinkLost | kStorageFatal | kUtpError | kHostFatal | kBusFatal, kWanted = kDone | kLinkError | kFatal;
inline constexpr uint32_t kReady = 0xfu; /* host status: storage present, both lists and the link's commands ready */

/* The link sleeps after 10 ms (100 times 100 us) without a request. With Linux's 1 ms it also slept between reads that follow each other, and each took
 * two to ten times as long; 10 ms was the shortest of the measured times (1, 3.5, 10, 100 ms) that is as fast as no sleep */
inline constexpr uint32_t kSleepAfter = 2u << 10 | 100u;

inline constexpr uint32_t kSlotsMost = 32u, kListBytes = kSlotsMost * 32u;
/* Each slot's own memory: the command, the answer, and where the data goes. In bytes */
inline constexpr uint32_t kSlotBytes = 8192u, kAnswerAt = 512u, kPiecesAt = 1024u, kPieces = (kSlotBytes - kPiecesAt) / 16u, kPieceMost = 256u << 10;

struct Piece {
    uint64_t pa;
    uint32_t bytes;
};

enum class Result : uint8_t { Ok, Again, Refused, Failed };
struct Answer {
    Result result = Result::Failed;
    uint8_t overall = 0xff, response = 0xff, status = 0xff, sense = 0, code = 0, qualifier = 0; /* for the log */
    uint32_t missing = 0;                                                                       /* bytes that did not come */
    uint32_t value = 0;                                                                         /* a query's */
};

/* Regs: rd32(), wr32(), and barrier() between memory and registers. Memory: contiguous, not cached, and only read and written in words. */
template <class Regs> struct Host {
    Regs *regs = nullptr;
    volatile uint32_t *list = nullptr; /* kListBytes, on a 1 KiB boundary */
    volatile uint32_t *memory = nullptr; /* kSlotBytes for each slot, on a 1 KiB boundary */
    uint64_t list_pa = 0, memory_pa = 0;
    uint32_t slots = 0;
    uint32_t issued = 0; /* with the caller's lock */

    volatile uint32_t *slot(uint32_t n) const noexcept { return memory + n * (kSlotBytes / 4u); }
    uint8_t answer_byte(uint32_t n, uint32_t at) const noexcept { return uint8_t(slot(n)[(kAnswerAt + at) / 4u] >> (at % 4u * 8u)); }

    void write(uint32_t reg, uint32_t value) noexcept {
        if (may_write(reg, value)) regs->wr32(reg, value);
    }

    /* Null, or why not. The storage gets nothing from it. wait(us) */
    template <class Wait> const char *take_over(Wait wait) noexcept {
        const uint32_t can = regs->rd32(kCapabilities);
        if (can == 0u || can == ~0u) return "the controller does not answer";
        if (!(can & 1u << 24)) return "no 64-bit addresses";
        if (!(regs->rd32(kHostEnable) & 1u)) return "Linux switched the controller off";
        if (regs->rd32(kDoorbell) || regs->rd32(kTaskDoorbell)) return "commands of Linux are still running";
        if ((list_pa | memory_pa) & 1023u) return "memory not aligned";
        slots = (can & 31u) + 1u;
        issued = 0;
        /* After this idle time (Linux: 1 ms) the controller lets the link sleep (hibern8), and then its status is not ready. Without it the link wakes up */
        const uint32_t idle = can & 1u << 23 ? regs->rd32(kIdleTimer) : 0u;
        if (idle) write(kIdleTimer, 0);
        for (uint32_t i = 0; (regs->rd32(kHostStatus) & kReady) != kReady; ++i) {
            if (i == 1000u) {
                if (idle) write(kIdleTimer, idle);
                return "the link is not up";
            }
            wait(100u);
        }
        write(kEnable, 0);
        write(kListRun, 0);
        write(kTaskRun, 0);
        for (uint32_t i = 0; regs->rd32(kListRun) & 1u; ++i) {
            if (i == 1000u) return "the list does not stop";
            wait(1u);
        }
        for (uint32_t i = 0; i < kListBytes / 4u; ++i) list[i] = 0;
        regs->barrier();
        write(kListLow, uint32_t(list_pa));
        write(kListHigh, uint32_t(list_pa >> 32));
        if (regs->rd32(kListLow) != uint32_t(list_pa) || regs->rd32(kListHigh) != uint32_t(list_pa >> 32)) return "it does not take the list";
        write(kStatus, regs->rd32(kStatus));
        write(kListRun, 1);
        if (!(regs->rd32(kListRun) & 1u)) return "the list does not start";
        if (idle) write(kIdleTimer, kSleepAfter); /* a command wakes the link by itself */
        write(kEnable, kWanted);
        return nullptr;
    }

    /* Where the data of slot n goes. False if there is no room or the address does not fit */
    bool piece(uint32_t n, uint32_t &count, uint64_t pa, uint64_t bytes) noexcept {
        if (!bytes || (pa | bytes) & 3u) return false;
        while (bytes) {
            const uint32_t now = bytes < kPieceMost ? uint32_t(bytes) : kPieceMost;
            if (count >= kPieces) return false;
            volatile uint32_t *const p = slot(n) + kPiecesAt / 4u + count++ * 4u;
            p[0] = uint32_t(pa);
            p[1] = uint32_t(pa >> 32);
            p[2] = 0;
            p[3] = now - 1u;
            pa += now;
            bytes -= now;
        }
        return true;
    }

    /* The only way to the storage: nothing else writes the doorbell. False if the command is not on the list */
    [[nodiscard]] bool issue(uint32_t n, Upiu u, uint32_t pieces) noexcept {
        if (n >= slots || issued & 1u << n || pieces > kPieces) return false;
        u.b[3] = uint8_t(n);
        if (!may_send(u)) return false;
        volatile uint32_t *const to = slot(n);
        const uint64_t pa = memory_pa + n * kSlotBytes;
        for (uint32_t i = 0; i < kUpiuBytes / 4u; ++i)
            to[i] = uint32_t{u.b[4 * i]} | uint32_t{u.b[4 * i + 1]} << 8 | uint32_t{u.b[4 * i + 2]} << 16 | uint32_t{u.b[4 * i + 3]} << 24;
        for (uint32_t i = kUpiuBytes / 4u; i < kAnswerAt / 4u; ++i) to[i] = 0;
        for (uint32_t i = kAnswerAt / 4u; i < kPiecesAt / 4u; ++i) to[i] = 0;
        volatile uint32_t *const d = list + n * 8u;
        d[0] = 1u << 28 | (u.b[1] & kFromStorage ? 2u << 25 : 0u) | 1u << 24; /* UFS storage; data to memory or none; interrupt */
        d[1] = 0;
        d[2] = 0xfu; /* result: none yet */
        d[3] = 0;
        d[4] = uint32_t(pa);
        d[5] = uint32_t(pa >> 32);
        d[6] = kAnswerAt / 4u << 16 | (kPiecesAt - kAnswerAt) / 4u;
        d[7] = kPiecesAt / 4u << 16 | pieces;
        regs->barrier();
        issued |= 1u << n;
        write(kDoorbell, 1u << n);
        return true;
    }

    /* The slots whose commands have ended. They stay so until release() */
    uint32_t ended() const noexcept { return issued ? issued & ~regs->rd32(kDoorbell) : 0u; }
    void release(uint32_t n) noexcept { issued &= ~(1u << n); }

    /* What came of slot n, which has ended */
    Answer answer(uint32_t n) const noexcept {
        regs->barrier();
        Answer a;
        a.overall = uint8_t(list[n * 8u + 2u]);
        if (a.overall) return a;
        const uint8_t sent = uint8_t(slot(n)[0]), kind = answer_byte(n, 0);
        if (answer_byte(n, 3) != n) return a;
        a.response = answer_byte(n, 6);
        if (sent == kNopOut) {
            if (kind == kNopIn && !a.response) a.result = Result::Ok;
            return a;
        }
        if (sent == kQueryRequest) {
            if (kind != kQueryResponse) return a;
            a.result = a.response ? Result::Refused : Result::Ok;
            for (uint32_t i = 20; i < 24; ++i) a.value = a.value << 8 | answer_byte(n, i);
            return a;
        }
        if (kind != kResponse) return a;
        a.status = answer_byte(n, 7);
        if (answer_byte(n, 1) & 0x20u) /* fewer bytes than asked for */
            for (uint32_t i = 12; i < 16; ++i) a.missing = a.missing << 8 | answer_byte(n, i);
        if (a.status == 0u) {
            a.result = a.response || answer_byte(n, 1) & 0x40u ? Result::Failed : Result::Ok;
        } else if (a.status == 2u) { /* CHECK CONDITION, with 18 bytes of sense data */
            a.sense = answer_byte(n, 34 + 2) & 15u;
            a.code = answer_byte(n, 34 + 12);
            a.qualifier = answer_byte(n, 34 + 13);
            a.result = a.sense == 6u || a.sense == 11u ? Result::Again : Result::Refused; /* UNIT ATTENTION, ABORTED COMMAND */
        } else if (a.status == 8u || a.status == 0x28u) { /* BUSY, TASK SET FULL */
            a.result = Result::Again;
        }
        return a;
    }

    /* In the interrupt: what has happened, and silences the controller */
    uint32_t events() noexcept {
        const uint32_t now = regs->rd32(kStatus) & kWanted;
        if (now) write(kStatus, now);
        return now;
    }

    /* For good. True once the controller cannot reach the memory any more */
    template <class Wait> bool stop(Wait wait) noexcept {
        write(kEnable, 0);
        write(kListRun, 0);
        write(kHostEnable, 0);
        for (uint32_t i = 0; i < 10000u; ++i) {
            if (!(regs->rd32(kHostEnable) & 1u)) return true;
            wait(1u);
        }
        return false;
    }
};

} // namespace astro::ufs
