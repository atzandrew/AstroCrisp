// SPDX-License-Identifier: MIT
/* Whose turn it is on the GPU: one job at a time, for up to 128 programs in the seven address spaces that the GPU has room
 * for at once. After a job that fails or takes too long the GPU is started again, so the next one finds it in order. No macOS
 * in here either (gpu_test.cpp). Os brings two locks, the clock and the waiting.
 *
 * The lock for jobs is held while one runs. The one for the spaces is only held for the registers, and may be taken after
 * the first: memory can be taken from a program while another one's job runs. */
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

  public:
    uint32_t restarts{};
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
        if (!broken_ || restart()) {
            space = enter(owner, root);
            /* A GPU that no longer answers here gets one more chance */
            if (!space && restart()) space = enter(owner, root);
        }
        os_.unlock_spaces();
        auto result = Result::Busy;
        if (space && begin(r_, n, space, head)) {
            result = Result::TimedOut;
            os_.until(limit_us, [&] {
                const auto now = look(r_, n, space);
                if (now == Result::Busy) return false;
                result = now;
                return true;
            });
            r_.wr32(0x1004, 0x10001u << n);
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
        const bool good = restart();
        os_.unlock_spaces();
        os_.unlock_jobs();
        return good;
    }
};

} // namespace astro::gpu
