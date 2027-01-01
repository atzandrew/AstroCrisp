// SPDX-License-Identifier: MIT
/* The Mali-G57's registers: start and stop, address spaces, and the two job slots. No macOS in here, so g57_test.cpp runs it against a model.
 *
 * One thread uses this, and nobody else touches a register. Interrupt handlers only set a mask to 0 and wake it.
 *
 * Os has now() in microseconds, delay(us), and until(raw, bits, us): sleeps until one of `bits` is set in the interrupt register `raw`, false if the
 * time runs out. Waiting for an address space is the one thing that the GPU has no interrupt for. */
#pragma once
#include <stdint.h>

namespace astro::g57 {

namespace reg {
inline constexpr uint32_t kId = 0x0, kTilerFeatures = 0xc, kMmuFeatures = 0x14, kSpaces = 0x18, kCommand = 0x30, kStatus = 0x34;
inline constexpr uint32_t kGpuFault = 0x3c, kCores = 0x100, kTilers = 0x110, kL2s = 0x120, kCoherency = 0x304;
inline constexpr uint32_t kReady = 0x40, kOn = 0x80, kOff = 0xc0, kChanging = 0x100; /* behind kCores, kTilers and kL2s */
inline constexpr uint32_t kJobConfig = 0xf00, kCoreConfig = 0xf04;
/* Of each of the three interrupts: what is there. Behind it are clear, mask, and what is there and not masked */
inline constexpr uint32_t kGpuRaw = 0x20, kJobRaw = 0x1000, kMmuRaw = 0x2000, kClear = 4, kMask = 8, kSeen = 12;
inline constexpr uint32_t kRaw[] = {kGpuRaw, kJobRaw, kMmuRaw};
inline constexpr uint32_t kJobState = 0x1010;
inline constexpr uint32_t slot(uint32_t n) noexcept { return 0x1800 + n * 0x80; }
inline constexpr uint32_t kTail = 0x8, kCommandNow = 0x20, kJobStatus = 0x24, kHeadNext = 0x40, kCoresNext = 0x50, kConfigNext = 0x58, kCommandNext = 0x60;
inline constexpr uint32_t space(uint32_t n) noexcept { return 0x2400 + n * 0x40; }
inline constexpr uint32_t kRoot = 0x0, kAttributes = 0x8, kLock = 0x10, kSpaceCommand = 0x18, kFaultStatus = 0x1c, kFaultAddress = 0x20, kSpaceStatus = 0x28, kFormat = 0x30;
} // namespace reg

inline constexpr uint32_t kProduct = 0x9093, kFourCores = 0x50005;
inline constexpr uint32_t kFragment = 0, kOther = 1, kSlots = 2; /* slot 2 is for a second group of cores, which is not there */
inline constexpr uint32_t kSpaces = 8, kKernelSpace = 0;
inline constexpr uint32_t kGpuFaults = 1u | 1u << 7, kResetDone = 1u << 8, kPowerChanged = 3u << 9, kCleanDone = 1u << 17;
inline constexpr uint32_t kCommandLimit = 100'000, kResetLimit = 100'000, kPowerLimit = 20'000, kDummyLimit = 5'000; /* us */

/* How a chain ended, as the slot says it */
namespace status {
inline constexpr uint32_t kDone = 1, kStopped = 3, kTerminated = 4, kBusFault = 0x48, kOutOfMemory = 0x60;
}

enum class Start { Ok, WrongGpu, NoReset, NoCache, NoCores, NoTiler, NoSpace, NoDummy };
enum class Stop { TakenBack, Asked };

struct Fault {
    uint32_t status;
    uint64_t address;
    bool bus; /* of the bus, which counts more than one of a page */
    bool translation() const noexcept { return !bus && (status & 0xf8u) == 0xc0u; } /* there is no page: the only kind that can be repaired */
};
struct Ended {
    bool ended;
    uint32_t status;
    uint64_t tail; /* where a stopped chain goes on, 0: at its head */
};

/* What LOCKADDR wants for the bytes `first` to `last`: 32 KB or more, in size and place a power of two */
inline constexpr uint64_t lock_region(uint64_t first, uint64_t last) noexcept {
    const uint64_t differ = first ^ last;
    uint32_t width = differ ? 64u - uint32_t(__builtin_clzll(differ)) : 0u;
    if (width < 15u) width = 15u;
    return (width > 47u ? 0u : first >> width << width) | (width > 47u ? 63u : width - 1u);
}

template <class Region, class Os> class Hardware {
    Region &r_;
    Os &os_;
    bool flag_[kSlots]{}; /* of the last chain. The opposite one in the next, so that a stop never hits the chain after the one it is for */

    void wr64(uint32_t at, uint64_t v) noexcept { r_.wr32(at, uint32_t(v)), r_.wr32(at + 4u, uint32_t(v >> 32)); }
    uint64_t rd64(uint32_t at) noexcept {
        const uint64_t low = r_.rd32(at);
        return low | uint64_t{r_.rd32(at + 4u)} << 32;
    }
    bool idle(uint32_t n) noexcept {
        for (uint32_t us = 0u; r_.rd32(reg::space(n) + reg::kSpaceStatus) & 1u; ++us) {
            if (us == kCommandLimit) return false;
            os_.delay(1u);
        }
        return true;
    }
    bool command(uint32_t n, uint32_t what) noexcept {
        if (!idle(n)) return false;
        r_.wr32(reg::space(n) + reg::kSpaceCommand, what);
        return idle(n);
    }
    /* Parts of a kind on or off, and waits until all are. `kind`: the register that says which there are */
    bool power(uint32_t kind, uint32_t parts, bool on) noexcept {
        r_.wr32(reg::kGpuRaw + reg::kClear, kPowerChanged);
        r_.wr32(kind + (on ? reg::kOn : reg::kOff), parts);
        const uint64_t end = os_.now() + kPowerLimit;
        for (;;) {
            const uint64_t now = os_.now(); /* before the look: a thread that had no core for long still sees what has come */
            if ((r_.rd32(kind + reg::kReady) & parts) == (on ? parts : 0u) && !(r_.rd32(kind + reg::kChanging) & parts)) return true;
            if (now >= end || !os_.until(reg::kGpuRaw, kPowerChanged, uint32_t(end - now))) return false;
            r_.wr32(reg::kGpuRaw + reg::kClear, kPowerChanged); /* and look again: it may be about another part */
        }
    }
    bool reset(uint32_t how) noexcept {
        r_.wr32(reg::kGpuRaw + reg::kClear, kResetDone);
        r_.wr32(reg::kCommand, how);
        return os_.until(reg::kGpuRaw, kResetDone, kResetLimit);
    }

  public:
    Hardware(Region &r, Os &os) noexcept : r_(r), os_(os) {}

    void mask_all() noexcept {
        for (const uint32_t raw : reg::kRaw)
            r_.wr32(raw + reg::kMask, 0u);
    }

    /* What may wake the thread while it sleeps. Lines stay up as long as their bit is set, so nothing is lost between a look and this. A space that
     * waits for memory has to be left out of `mmu`, or it would wake the thread for ever */
    void listen(uint32_t gpu, uint32_t jobs, uint32_t mmu) noexcept {
        r_.wr32(reg::kGpuRaw + reg::kMask, gpu);
        r_.wr32(reg::kJobRaw + reg::kMask, jobs);
        r_.wr32(reg::kMmuRaw + reg::kMask, mmu);
    }

    /* From whatever state it is in, with power and clock on. `root` and `dummy`: tables and chain of the kernel's own space. After it no space but that
     * one is open, and nothing runs. NoReset: only without power it will forget what it does */
    Start start(uint64_t root, uint64_t dummy) noexcept {
        mask_all();
        if (r_.rd32(reg::kId) >> 16 != kProduct || r_.rd32(reg::kCores) != kFourCores || r_.rd32(reg::kL2s) != 1u) return Start::WrongGpu;
        if (!reset(1u) /* soft: lets what is on the bus end */ && !reset(2u)) return Start::NoReset;
        mask_all();
        for (const uint32_t raw : reg::kRaw)
            r_.wr32(raw + reg::kClear, ~0u);
        r_.wr32(reg::kJobConfig, 15u << 16);                             /* vertices of a group */
        r_.wr32(reg::kCoreConfig, r_.rd32(reg::kCoreConfig) | 1u << 29); /* errata TTRX-2968 and TTRX-3162. A reset clears it */
        r_.wr32(reg::kCoherency, 31u);                                   /* it does not see the CPU's caches */
        if (!power(reg::kL2s, 1u, true)) return Start::NoCache;
        if (!power(reg::kCores, kFourCores, true)) return Start::NoCores;
        if (!power(reg::kTilers, 1u, true)) return Start::NoTiler;
        if (!open(kKernelSpace, root)) return Start::NoSpace;
        /* Erratum TTRX-3485: the first job after power comes back has to be one over many tiles that writes nothing. Also shows that the GPU works */
        if (!begin(kFragment, kKernelSpace, dummy, true) || !os_.until(reg::kJobRaw, 0x10001u << kFragment, kDummyLimit)) return Start::NoDummy;
        const Ended e = collect(kFragment);
        return e.ended && e.status == status::kDone ? Start::Ok : Start::NoDummy;
    }

    /* Before its power goes, with both slots empty. The L2 is cleaned before the cores go off (erratum TTRX-921), and it stays on itself: it must
     * not be switched off by register at full clock (GPU2017-1336) */
    bool stop() noexcept {
        r_.wr32(reg::kGpuRaw + reg::kClear, kCleanDone);
        r_.wr32(reg::kCommand, 8u);
        const bool good = os_.until(reg::kGpuRaw, kCleanDone, kCommandLimit) && power(reg::kCores, kFourCores, false) && power(reg::kTilers, 1u, false);
        mask_all();
        return good;
    }

    /* What the GPU has to say about itself, as bits of kGpuFaults, and why. A job that suffers from it ends with a status of its own */
    uint32_t gpu_faults(uint32_t &why) noexcept {
        const uint32_t seen = r_.rd32(reg::kGpuRaw) & kGpuFaults;
        if (!seen) return 0u;
        why = r_.rd32(reg::kGpuFault);
        r_.wr32(reg::kGpuRaw + reg::kClear, seen);
        return seen;
    }

    /* ---- Address spaces. False: the GPU gives no answer and has to start again ---- */

    bool open(uint32_t n, uint64_t root) noexcept {
        if (!flush(n)) return false;
        r_.wr32(reg::kMmuRaw + reg::kClear, 0x10001u << n); /* else a fault that is left over would seem to be the new owner's */
        wr64(reg::space(n) + reg::kRoot, root);
        wr64(reg::space(n) + reg::kAttributes, 0x8fu);
        /* 48 bits, tables of 4 KB, which the L2 may keep */
        wr64(reg::space(n) + reg::kFormat, 1u << 30 | 2u << 24 | 7u << 6 | 6u);
        return command(n, 1u);
    }
    /* Nothing is reachable from now on, and nothing of it is left in the caches. What still waits for a page ends with a fault */
    bool close(uint32_t n) noexcept {
        if (!flush(n)) return false;
        wr64(reg::space(n) + reg::kRoot, 0u);
        wr64(reg::space(n) + reg::kAttributes, 0u);
        wr64(reg::space(n) + reg::kFormat, 1u);
        if (!command(n, 1u)) return false;
        r_.wr32(reg::kMmuRaw + reg::kClear, 0x10001u << n);
        return true;
    }
    /* There are new pages from `first` to `last`. An access that has waited for one is made again */
    bool added(uint32_t n, uint64_t first, uint64_t last) noexcept {
        if (!idle(n)) return false;
        wr64(reg::space(n) + reg::kLock, lock_region(first, last));
        return command(n, 2u) && command(n, 4u);
    }
    /* Pages are gone from the tables: after this the GPU has nothing of them, and they may belong to somebody else */
    bool removed(uint32_t n, uint64_t first, uint64_t last) noexcept {
        if (!idle(n)) return false;
        wr64(reg::space(n) + reg::kLock, lock_region(first, last));
        return command(n, 2u) && command(n, 5u);
    }
    bool flush(uint32_t n) noexcept { return removed(n, 0u, ~0ull); }

    uint32_t faults() noexcept { return r_.rd32(reg::kMmuRaw); } /* bit n: a page, 16 + n: the bus */
    Fault fault(uint32_t n) noexcept {
        return {r_.rd32(reg::space(n) + reg::kFaultStatus), rd64(reg::space(n) + reg::kFaultAddress), (faults() & 0x10000u << n) != 0u};
    }
    /* The pages are in the tables now. First the bit goes: once an access is made again the next fault may come, and it would be lost */
    bool repaired(uint32_t n, uint64_t first, uint64_t last) noexcept {
        r_.wr32(reg::kMmuRaw + reg::kClear, 1u << n);
        return added(n, first, last);
    }
    void clear_fault(uint32_t n) noexcept { r_.wr32(reg::kMmuRaw + reg::kClear, 0x10001u << n); }

    /* ---- Job slots. One chain on a slot: the second place is not used yet ---- */

    /* False: the slot has one. `again`: nothing is written into the jobs' headers, so the chain can run any number of times, but not go on after a stop */
    bool begin(uint32_t n, uint32_t space, uint64_t head, bool again = false) noexcept {
        const uint32_t s = reg::slot(n);
        if (r_.rd32(s + reg::kCommandNext)) return false;
        flag_[n] = !flag_[n];
        wr64(s + reg::kHeadNext, head);
        wr64(s + reg::kCoresNext, kFourCores);
        /* The caches are cleaned and emptied before and after */
        r_.wr32(s + reg::kConfigNext, space | 3u << 8 | uint32_t(flag_[n]) << 11 | 3u << 12 | uint32_t(again) << 15 | 8u << 16);
        r_.wr32(s + reg::kCommandNext, 1u);
        return true;
    }
    /* Softly: it can go on later, and may first finish the tasks that run. TakenBack: it had not begun, and collect() will not say anything about it */
    Stop stop(uint32_t n, bool hard) noexcept {
        const uint32_t s = reg::slot(n);
        r_.wr32(s + reg::kCommandNext, 0u);
        if (r_.rd32(s + reg::kHeadNext) || r_.rd32(s + reg::kHeadNext + 4u)) { /* the GPU writes 0 when it takes one */
            wr64(s + reg::kHeadNext, 0u);
            flag_[n] = !flag_[n]; /* the one before it may still run, and the next has to differ from that */
            return Stop::TakenBack;
        }
        r_.wr32(s + reg::kCommandNow, (hard ? 5u : 4u) + (flag_[n] ? 2u : 0u));
        return Stop::Asked;
    }
    /* What has become of the chain on a slot. Only for a slot that has one */
    Ended collect(uint32_t n) noexcept {
        const uint32_t bits = r_.rd32(reg::kJobRaw) & 0x10001u << n;
        if (!bits) return {};
        Ended e{true, status::kDone, 0u};
        if (bits >> 16) /* before the clear, after which the slot may have something new */
            e.status = r_.rd32(reg::slot(n) + reg::kJobStatus), e.tail = rd64(reg::slot(n) + reg::kTail);
        r_.wr32(reg::kJobRaw + reg::kClear, bits);
        if (!(bits >> 16) && r_.rd32(reg::kJobState) & 0x10001u << n) return {}; /* it is still there, so this was about another one */
        return e;
    }
};

} // namespace astro::g57
