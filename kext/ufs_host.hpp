// SPDX-License-Identifier: MIT
#pragma once
/* A UFS host controller (JEDEC UFSHCI 2.x) with one list of commands. No kernel in here: ufs_test.cpp has it work with a model and with
 * QEMU's controller.
 *
 * There are two ways to begin. take_over() is for a controller that is already running, and changes nothing about the link or the storage.
 * start() begins from nothing: it resets the storage, brings up the link, starts the storage and raises the speed. It is also the way back after a
 * fault. What the storage has only in its cache is lost by it, so the caller has to know whether there was something (astro_ufs.cpp). */
#include "ufs_command.hpp"

namespace astro::ufs {

enum Reg : uint32_t {
    kCapabilities = 0x00, kVersion = 0x08, kIdleTimer = 0x18, kStatus = 0x20, kEnable = 0x24, kHostStatus = 0x30, kHostEnable = 0x34,
    kLinkErrors = 0x38, /* to 0x48: five registers, and reading empties them */
    kLink = 0x90, kLinkArgument = 0x94, /* a command for the link, and its three arguments */
    kOwnClock = 0x140, kReferenceClock = 0x144, /* MediaTek's */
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
/* And those only while start() is at work */
constexpr bool may_write_at_start(uint32_t reg, uint32_t value) noexcept {
    switch (reg) {
    case kHostEnable: return value == 1u;
    case kLink: case kLinkArgument: case kLinkArgument + 4u: case kLinkArgument + 8u: return true; /* tell() has checked it */
    case kOwnClock: return (value & 0x80u) != 0u;
    default: return false;
    }
}

/* What the link can be told (MIPI UniPro). Only these attributes are ever set, and only those of our own side */
enum Tell : uint32_t { kGet = 0x01, kSet = 0x02, kGetPeer = 0x03, kStartLink = 0x16 };
enum Attribute : uint32_t {
    kOwnLcc = 0x155e, kLanesOut = 0x1560, kConnectedOut = 0x1561, kGearOut = 0x1568, kTerminationOut = 0x1569, kSeries = 0x156a, kPowerMode = 0x1571,
    kLanesIn = 0x1580, kConnectedIn = 0x1581, kGearIn = 0x1583, kTerminationIn = 0x1584, kGearMost = 0x1587, kTimes = 0x15b0, /* six */
    kLocalTimes = 0xd041, /* three */
    kClockForce = 0xd0a1, kSavePower = 0xd0a6, kPowerDown = 0xd0a8 /* MediaTek's */
};
constexpr bool may_tell(uint32_t command, uint32_t attribute) noexcept {
    if (command == kGet || command == kGetPeer) return true;
    if (command == kStartLink) return attribute == 0u;
    if (command != kSet) return false;
    switch (attribute) {
    case kOwnLcc: case kLanesOut: case kGearOut: case kTerminationOut: case kSeries: case kPowerMode: case kLanesIn: case kGearIn: case kTerminationIn:
    case kClockForce: case kSavePower: case kPowerDown: return true;
    default: return (attribute >= kTimes && attribute < kTimes + 6u) || (attribute >= kLocalTimes && attribute < kLocalTimes + 3u);
    }
}
inline constexpr uint32_t kSpeedDone = 1u << 4, kTold = 1u << 10; /* in the interrupt status, only looked at by start() */
inline constexpr uint32_t kFast = 0x11u, kSpeedGood = 1u;         /* both directions at high speed; what the host status says then, bits 8 to 10 */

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

/* Of a command's overall result: the connection failed, the controller or the storage did, or nobody has finished it. The others (1 to 4) are about
 * the command itself, and would come again */
constexpr bool fault(uint8_t overall) noexcept { return overall == 5u || overall == 7u || overall == 8u || overall == 15u; }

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
    Window window{};       /* where writing is allowed: nowhere, until somebody opens it */
    bool starting = false; /* start() is at work */
    bool mediatek = false; /* the Astro's controller, and not QEMU's */
    uint32_t gear = 0, lanes = 0; /* what start() has reached; 0 after take_over() */

    volatile uint32_t *slot(uint32_t n) const noexcept { return memory + n * (kSlotBytes / 4u); }
    uint8_t answer_byte(uint32_t n, uint32_t at) const noexcept { return uint8_t(slot(n)[(kAnswerAt + at) / 4u] >> (at % 4u * 8u)); }

    void write(uint32_t reg, uint32_t value) noexcept {
        if (may_write(reg, value) || (starting && may_write_at_start(reg, value))) regs->wr32(reg, value);
    }

    /* Our own list in the place of what was there. Null, or why not */
    template <class Wait> const char *open_list(Wait wait) noexcept {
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
        return nullptr;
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
        if (const char *why = open_list(wait)) return why;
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

    uint64_t placed(uint32_t n, uint32_t pieces) const noexcept {
        uint64_t bytes = 0;
        for (uint32_t i = 0; i < pieces; ++i) bytes += uint64_t{slot(n)[kPiecesAt / 4u + i * 4u + 3u]} + 1u;
        return bytes;
    }

    /* The only way to the storage: nothing else writes the doorbell. False if the command is not on a list */
    [[nodiscard]] bool issue(uint32_t n, Upiu u, uint32_t pieces) noexcept {
        if (n >= slots || issued & 1u << n || pieces > kPieces) return false;
        u.b[3] = uint8_t(n);
        if (!may_send(u) && !may_change(u, window, starting)) return false;
        const bool out = u.b[1] & kToStorage;
        if (out && placed(n, pieces) != be32(u.b + 12)) return false; /* else the storage would get what lies behind */
        volatile uint32_t *const to = slot(n);
        const uint64_t pa = memory_pa + n * kSlotBytes;
        for (uint32_t i = 0; i < kUpiuBytes / 4u; ++i)
            to[i] = uint32_t{u.b[4 * i]} | uint32_t{u.b[4 * i + 1]} << 8 | uint32_t{u.b[4 * i + 2]} << 16 | uint32_t{u.b[4 * i + 3]} << 24;
        for (uint32_t i = kUpiuBytes / 4u; i < kAnswerAt / 4u; ++i) to[i] = 0;
        for (uint32_t i = kAnswerAt / 4u; i < kPiecesAt / 4u; ++i) to[i] = 0;
        volatile uint32_t *const d = list + n * 8u;
        d[0] = 1u << 28 | (u.b[1] & kFromStorage ? 2u << 25 : out ? 1u << 25 : 0u) | 1u << 24; /* UFS storage; data to or from memory, or none; interrupt */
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

    void request_clock() noexcept { regs->wr32(kReferenceClock, 1u); } /* the Astro's only */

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

    /* ---- From nothing. All of it looks at the registers and needs no interrupts: they are off until the end */

    template <class Ready, class Wait> bool until(uint32_t us, Wait wait, Ready ready) noexcept {
        for (uint32_t t = 0; !ready(); t += 50u) {
            if (t >= us) return false;
            wait(50u);
        }
        return true;
    }
    /* A command for the link. With "speed" its end is the change of the speed */
    template <class Wait> bool tell(uint32_t command, uint32_t attribute, uint32_t &value, Wait wait, bool speed = false) noexcept {
        if (!starting || !may_tell(command, attribute)) return false;
        if (!until(50'000u, wait, [&] { return regs->rd32(kHostStatus) & 8u; })) return false;
        write(kStatus, kTold | kSpeedDone);
        write(kLinkArgument, attribute << 16);
        write(kLinkArgument + 4u, 0);
        write(kLinkArgument + 8u, command == kSet ? value : 0u);
        regs->barrier();
        write(kLink, command);
        if (!until(500'000u, wait, [&] { return regs->rd32(kStatus) & kTold; })) return false;
        const uint32_t result = regs->rd32(kLinkArgument + 4u) & 0xffu;
        if (command == kGet || command == kGetPeer) value = regs->rd32(kLinkArgument + 8u);
        write(kStatus, kTold);
        if (result) return false;
        if (!speed) return true;
        if (!until(500'000u, wait, [&] { return regs->rd32(kStatus) & kSpeedDone; })) return false;
        write(kStatus, kSpeedDone);
        return (regs->rd32(kHostStatus) >> 8 & 7u) == kSpeedGood;
    }
    template <class Wait> bool set(uint32_t attribute, uint32_t value, Wait wait) noexcept { return tell(kSet, attribute, value, wait); }

    template <class Wait> bool controller_on(Wait wait) noexcept {
        for (uint32_t tries = 0; tries < 3u; ++tries) {
            if (!stop(wait)) continue;
            if (mediatek) write(kOwnClock, regs->rd32(kOwnClock) | 0x80u); /* its clock before it is on, as Linux does */
            write(kHostEnable, 1);
            wait(600u); /* the bit falls and rises again */
            if (until(50'000u, wait, [&] { return regs->rd32(kHostEnable) & 1u; })) return true;
        }
        return false;
    }
    template <class Wait> bool link_on(Wait wait) noexcept {
        for (uint32_t tries = 0; tries < 4u; ++tries) {
            if (tries && !controller_on(wait)) return false;
            uint32_t v = 0;
            if (mediatek) { /* awake; no line control from our side; no deep sleep (bit 6) */
                if (!set(kPowerDown, 0, wait) || !set(kOwnLcc, 0, wait) || !tell(kGet, kSavePower, v, wait) || !set(kSavePower, v & ~(1u << 6), wait)) continue;
            }
            v = 0;
            if (tell(kStartLink, 0, v, wait) && regs->rd32(kHostStatus) & 1u) return true;
        }
        return false;
    }
    /* A command of start()'s own, without data, in slot 0 */
    template <class Wait> Answer ask(const Upiu &u, Wait wait) noexcept {
        Answer a;
        if (!issue(0, u, 0)) return a;
        if (until(1'500'000u, wait, [&] { return ended() & 1u; })) a = answer(0);
        release(0); /* without an answer start() ends, and the controller goes off */
        return a;
    }
    template <class Wait> const char *speed_up(Wait wait) noexcept {
        uint32_t out = 0, in = 0, ours = 0, theirs = 0;
        if (!tell(kGet, kConnectedOut, out, wait) || !tell(kGet, kConnectedIn, in, wait) || !tell(kGet, kGearMost, ours, wait) || !tell(kGetPeer, kGearMost, theirs, wait))
            return "the link does not say what it can do";
        if (!out || out != in || out > 2u || !ours || !theirs) return "the link has odd lanes or speeds";
        const uint32_t most = ours < theirs ? ours : theirs, use = most < 3u ? most : 3u; /* gear 3 is the most of this controller */
        const uint32_t to[][2] = {{kGearIn, use}, {kLanesIn, in}, {kTerminationIn, 1}, {kGearOut, use}, {kLanesOut, out}, {kTerminationOut, 1}, {kSeries, 2 /* rate B */},
                                  {kTimes, 8191}, {kTimes + 1, 65535}, {kTimes + 2, 32767}, {kTimes + 3, 8191}, {kTimes + 4, 65535}, {kTimes + 5, 32767},
                                  {kLocalTimes, 8191}, {kLocalTimes + 1, 65535}, {kLocalTimes + 2, 32767}};
        for (const auto &t : to)
            if (!set(t[0], t[1], wait)) return "the link does not take its settings";
        uint32_t mode = kFast;
        if (!tell(kSet, kPowerMode, mode, wait, true)) return "the link does not get fast";
        gear = use;
        lanes = out;
        return nullptr;
    }

    /* The controller, the link and the storage from nothing, or after a fault. Nothing may be under way: the caller forgets or repeats what was.
     * The controller's clocks have to be on. reset(high): the storage's reset pin. Null, or why not; then the controller is off */
    template <class Wait, class Reset> const char *start(Wait wait, Reset reset) noexcept {
        const uint32_t can = regs->rd32(kCapabilities);
        if (can == 0u || can == ~0u) return "the controller does not answer";
        if (!(can & 1u << 24)) return "no 64-bit addresses";
        if ((list_pa | memory_pa) & 1023u) return "memory not aligned";
        slots = (can & 31u) + 1u;
        issued = gear = lanes = 0;
        starting = true;
        const char *const why = start_steps(wait, reset, can);
        starting = false;
        if (why) (void)stop(wait);
        return why;
    }
    template <class Wait, class Reset> const char *start_steps(Wait wait, Reset reset, uint32_t can) noexcept {
        write(kEnable, 0);
        reset(false);
        const bool off = stop(wait);
        wait(15u);
        reset(true);
        if (!off) return "the controller does not stop";
        wait(15'000u);
        if (!controller_on(wait)) return "the controller does not start";
        if (can & 1u << 23) write(kIdleTimer, 0);
        /* Twice, as in Linux: after a reset the first time only wakes the storage */
        if (!link_on(wait) || !link_on(wait)) return "the link does not start";
        if (mediatek) { /* clocks rest when nothing moves */
            uint32_t v = 0;
            if (!tell(kGet, kSavePower, v, wait) || !set(kSavePower, v | 1u << 0 | 1u << 2 | 1u << 3, wait) || !tell(kGet, kClockForce, v, wait) ||
                !set(kClockForce, v & ~(1u << 5), wait))
                return "the link does not take its settings";
        }
        for (uint32_t i = 0; i < 5u; ++i) (void)regs->rd32(kLinkErrors + 4u * i); /* starting leaves some there, and reading empties them */
        if ((regs->rd32(kHostStatus) & kReady) != kReady) return "the link is not up";
        if (const char *why = open_list(wait)) return why;
        Answer a;
        for (uint32_t i = 0; i < 10u && a.result != Result::Ok; ++i) {
            a = ask(nop(), wait);
            if (a.overall == 0xffu) break; /* none at all: the slot is still busy */
        }
        if (a.result != Result::Ok) return "the storage does not answer";
        if (ask(start_storage(), wait).result != Result::Ok) return "the storage does not start";
        for (uint32_t i = 0;; ++i) {
            a = ask(query(kReadFlag, kDeviceInit, 0, 0), wait);
            if (a.result == Result::Ok && !(a.value & 1u)) break;
            if (a.overall == 0xffu || i == 1500u) return "the storage does not get ready";
            wait(1000u);
        }
        if (mediatek)
            if (const char *why = speed_up(wait)) return why;
        if (can & 1u << 23) write(kIdleTimer, kSleepAfter);
        write(kStatus, regs->rd32(kStatus));
        write(kEnable, kWanted);
        return nullptr;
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
