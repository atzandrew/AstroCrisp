// SPDX-License-Identifier: MIT
/* Whose turn it is on the GPU: one job at a time, for up to 128 programs in the seven address spaces that the GPU has room
 * for at once. After a job that fails or takes too long the GPU is started again, so the next one finds it in order. No macOS
 * in here either (gpu_test.cpp). Os brings two locks, the clock and the waiting.
 *
 * The lock for jobs is held while one runs. The one for the spaces is only held for the registers, and may be taken after
 * the first: memory can be taken from a program while another one's job runs. Os also has grow(), for the tiler's memory.
 * It is called with the lock for jobs held and takes the one for the programs' memory (vm_lock()). So nobody may ask for the lock for jobs
 * with that one held. Only run() and leave() take the lock for jobs, and Malum's close_vm() calls leave() before it locks. What is called
 * with vm_lock() held, forget_pages() and changed(), takes the one for the spaces only.
 *
 * rest() takes the GPU's power away until the next job. From then on no register may be read, and no space is in use, so forget_pages() and changed()
 * find nothing to do. Os has power(), and listen() for its interrupts: after listen(false) no handler runs any more. */
#pragma once
#include "gpu_hw.hpp"

namespace astro::gpu {

template <class Region, class Os> class Jobs {
    static constexpr uint32_t kFirst = 1u, kSpaces = 8u;
    struct Space {
        uintptr_t owner;
        uint64_t root, used;
        bool stale; /* the tables have changed since the GPU last looked */
    };
    Region &r_;
    Features &info_;
    Os &os_;
    Space spaces_[kSpaces]{};
    uint64_t turn_{};
    bool started_{}, broken_{};
    bool on_{true}; /* it has power. Changes with both locks held */

    static void pause(unsigned us) noexcept { Os::delay(us); }
    auto registers() noexcept { return malum::g610::AddressSpaces(r_, info_, &pause); }
    uint32_t find(uintptr_t owner) const noexcept {
        for (uint32_t n = kFirst; n < kSpaces; ++n)
            if (owner && spaces_[n].owner == owner) return n;
        return 0u;
    }

    /* Both locks held, no job running that anybody still wants */
    bool restart() noexcept {
        for (auto &s : spaces_)
            s = {};
        const bool good = gpu::start(r_, info_, &pause) == Result::Ok;
        broken_ = !good;
        ++restarts;
        return good;
    }

    /* Both locks held. False: it has no power, and nothing may touch it */
    bool wake() noexcept {
        if (on_) return true;
        if (!os_.power(true)) return false;
        on_ = true;
        ++wakes;
        broken_ = gpu::start(r_, info_, &pause) != Result::Ok;
        os_.listen(true);
        return true;
    }

    /* Both locks held. 0: the GPU does not take it */
    uint32_t enter(uintptr_t owner, uint64_t root) noexcept {
        uint32_t n = find(owner);
        if (!n) {
            n = kFirst;
            for (uint32_t i = kFirst; i < kSpaces; ++i)
                if (spaces_[i].used < spaces_[n].used) n = i;
            spaces_[n] = {};
            if (!registers().install(n, root)) return 0u;
            spaces_[n] = {owner, root, 0u, false};
        } else if (spaces_[n].stale) {
            if (!registers().flush(n)) return 0u;
            spaces_[n].stale = false;
        }
        spaces_[n].used = ++turn_;
        return n;
    }

    /* The job on slot n has stopped at a page that is not there. If that belongs to the tiler's memory, the job gets it and goes on. Lock
     * for jobs held, on the thread that waits for the job. */
    More more(uintptr_t owner, uint32_t n, uint32_t space) noexcept {
        malum::g610::Fault fault{};
        const uint32_t ended = r_.rd32(0x1000);
        if (ended & 0x10000u << n || r_.rd32(0x20) & malum::g610::faults || r_.rd32(0x2000) & 0x10000u << space) return More::No;
        if (ended & 1u << n) return More::There; /* done just now, and the fault is an old one: look() says so the next time */
        if (!registers().fault(space, fault) || (fault.status & 0xf8u) != 0xc0u) return More::No;
        const More got = os_.grow(owner, fault.va);
        if (got == More::No) return got;
        os_.lock_spaces();
        r_.wr32(0x2004, 1u << space); /* first: once it goes on, it may miss the next one */
        const bool good = look_again(r_, space, &pause);
        os_.unlock_spaces();
        grown += got == More::New;
        return good ? got : More::No;
    }

  public:
    uint32_t restarts{}, grown{}, wakes{}, rests{};
    struct {
        uint32_t job, status, address_space;
        uint64_t head, tail, va;
    } last{}; /* about the last failure */

    constexpr Jobs(Region &r, Features &f, Os &os) noexcept : r_(r), info_(f), os_(os) {}

    /* start() has gone well, and nothing has an address space */
    void open() noexcept { __atomic_store_n(&started_, true, __ATOMIC_RELEASE); }
    bool ready() const noexcept { return __atomic_load_n(&started_, __ATOMIC_ACQUIRE); }

    Result run(uintptr_t owner, uint64_t root, uint32_t n, uint64_t head, uint32_t limit_us) noexcept {
        if (!owner || !root || n > kComputeSlot) return Result::Busy;
        os_.lock_jobs();
        os_.lock_spaces();
        uint32_t space = 0u;
        if (wake() && (!broken_ || restart())) {
            space = enter(owner, root);
            /* A GPU that no longer answers here gets one more chance */
            if (!space && restart()) space = enter(owner, root);
        }
        os_.unlock_spaces();
        auto result = Result::Busy;
        if (space && begin(r_, n, space, head)) {
            auto got = More::No;
            const uint64_t from = os_.now();
            uint64_t waited = 0u, used = 0u; /* the time for new memory is not the job's. Everything else counts towards one limit */
            do {
                result = Result::TimedOut;
                os_.until(uint32_t(limit_us - used), [&] {
                    const auto now = look(r_, n, space);
                    const uint64_t begin = os_.now();
                    got = now == Result::Failed ? more(owner, n, space) : More::No;
                    if (now == Result::Busy || got == More::There) return false;
                    if (got == More::New) waited += os_.now() - begin;
                    else result = now;
                    return true;
                });
                used = os_.now() - from - waited;
            } while (got == More::New && used < limit_us);
            r_.wr32(0x1004, 0x10001u << n);
        }
        /* What is left of a fault that has its page by now. Else the next program in this space would seem to have it */
        if (result == Result::Ok && r_.rd32(0x2000) & 0x10001u << space) {
            os_.lock_spaces();
            r_.wr32(0x2004, 0x10001u << space);
            spaces_[space].stale = true; /* and the GPU looks at the tables again before the next job */
            os_.unlock_spaces();
        }
        if (space && result != Result::Ok) {
            last = {r_.rd32(slot(n, 0x24)), r_.rd32(0x2000), 0u, head, r_.rd32(slot(n, 0x8)) | uint64_t{r_.rd32(slot(n, 0xc))} << 32, 0u};
            if (malum::g610::Fault fault{}; registers().fault(space, fault)) last.address_space = fault.status, last.va = fault.va;
            r_.wr32(slot(n, 0x20), kHardStop);
            os_.lock_spaces();
            (void)restart();
            os_.unlock_spaces();
        }
        os_.unlock_jobs();
        return result;
    }

    /* Pages have gone from the owner's tables: true once the GPU cannot reach them any more */
    bool forget_pages(uintptr_t owner) noexcept {
        os_.lock_spaces();
        const uint32_t n = find(owner);
        const bool good = !n || registers().flush(n);
        if (n && good) spaces_[n].stale = false;
        if (!good) broken_ = true;
        os_.unlock_spaces();
        return good;
    }

    void changed(uintptr_t owner) noexcept {
        os_.lock_spaces();
        if (const uint32_t n = find(owner)) spaces_[n].stale = true;
        os_.unlock_spaces();
    }

    /* The owner has no job and will send none */
    bool leave(uintptr_t owner) noexcept {
        os_.lock_spaces();
        uint32_t n = find(owner);
        if (n && registers().install(n, 0u)) {
            spaces_[n] = {};
            n = 0u;
        }
        os_.unlock_spaces();
        if (!n) return true;
        os_.lock_jobs();
        os_.lock_spaces();
        const bool good = !on_ || restart(); /* without power it reaches nothing */
        os_.unlock_spaces();
        os_.unlock_jobs();
        return good;
    }

    /* Takes its power away, if may() still says so once no job can come in between. True if it is off now */
    template <class May> bool rest(May may) noexcept {
        os_.lock_jobs();
        os_.lock_spaces();
        if (on_ && !broken_ && may()) {
            malum::g610::mask_all(r_);
            os_.listen(false);
            const bool stopped = stop(r_, &pause);
            for (auto &s : spaces_) /* also if not: no job runs before a restart(), and parts of it may be off already */
                s = {};
            if (stopped) {
                on_ = false;
                ++rests;
                (void)os_.power(false); /* if that fails, power(true) will, too */
            } else {
                broken_ = true; /* the next job starts it again */
                os_.listen(true);
            }
        }
        const bool off = !on_;
        os_.unlock_spaces();
        os_.unlock_jobs();
        return off;
    }
};

} // namespace astro::gpu
