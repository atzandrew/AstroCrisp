// SPDX-License-Identifier: MIT
/* The GPU addresses of a connection: which ranges are taken, by what, and when an address, a page or a table may be used again. No macOS in here.
 *
 * Every function here takes the lock itself, so nobody calls one with it held. With Scheduler::work held only root() and added() are allowed.
 *
 * The life of a range: reserve(), enter() once or more, retire() when its handle is gone. Then the finisher, when all submissions have ended that may have
 * used it: due() takes it out of the tables, the GPU forgets it (Scheduler::forget), forgotten() makes its addresses free, and only then the caller lets go
 * of the object and so of its pages. If the GPU never answers, forgotten() is not called, and nothing of this is ever used again. */
#pragma once
#include "g57_tables.hpp"

namespace astro::g57 {

struct SpaceBase {}; /* what Connection points to */

template <class Os> class Space : public SpaceBase {
  public:
    typename Os::Lock lock; /* also guards the connection's handles (g57_objects.hpp) */

  private:
    static constexpr uint64_t kPiece = 2u << 20, kHeapLimit = 1ull << 32;
    static constexpr uint32_t kBatch = 256u, kHold = 16u; /* ranges that the GPU forgets together; tables or ranges for each time that the lock is held */

    /* Range::state: what it is, whether it ever had pages, whether it is in the list of retired ones, its height in the tree, and how many threads write
     * its entries without the lock */
    enum State : uint32_t { Free, Living, Retiring, Leaving, kState = 3u, kSeen = 4u, kListed = 8u, kHeight = 0xff00u, kWriter = 0x10000u };

    Os *os_ = nullptr;
    Tables<Os> tables_;
    Range *top_ = nullptr;                         /* by address, balanced */
    Range *retired_ = nullptr, *newest_ = nullptr; /* oldest first. Also those that keep() made living again, until due() comes by */
    bool out_ = false;                             /* due() has given out a list that forgotten() has not got back */
    uint64_t added_ = 0u; /* new entries that the GPU has not been told of, in units of 2 MB: the first, and above bit 32 the last + 1. 0: none */

    /* ---- The tree: no range overlaps another, and the heights of two neighbours differ by 1 at most ---- */

    static uint32_t height(const Range *r) noexcept { return r ? (r->state & kHeight) >> 8 : 0u; }
    static void measure(Range &r) noexcept {
        const uint32_t a = height(r.child[0]), b = height(r.child[1]);
        r.state = (r.state & ~uint32_t{kHeight}) | ((a > b ? a : b) + 1u) << 8;
    }
    static void become(Range &r, State s) noexcept { r.state = (r.state & ~uint32_t{kState}) | s; }
    void replace(Range *parent, Range *old, Range *now) noexcept {
        (parent ? parent->child[parent->child[1] == old] : top_) = now;
        if (now) now->parent = parent;
    }
    /* The child on `side` takes the place of `r` */
    Range *rotate(Range *r, uint32_t side) noexcept {
        Range *const c = r->child[side];
        replace(r->parent, r, c);
        r->child[side] = c->child[!side];
        if (r->child[side]) r->child[side]->parent = r;
        c->child[!side] = r, r->parent = c;
        measure(*r), measure(*c);
        return c;
    }
    void balance(Range *r) noexcept {
        for (; r; r = r->parent) {
            const uint32_t a = height(r->child[0]), b = height(r->child[1]), side = b > a;
            if ((side ? b - a : a - b) > 1u) {
                Range *const c = r->child[side];
                if (height(c->child[!side]) > height(c->child[side])) (void)rotate(c, !side);
                r = rotate(r, side);
            }
            measure(*r);
        }
    }
    void insert(Range &r) noexcept {
        Range *parent = nullptr, **at = &top_;
        while (*at)
            parent = *at, at = &parent->child[r.first > parent->first];
        r.parent = parent, *at = &r;
        balance(&r);
    }
    void erase(Range &r) noexcept {
        Range *from = r.parent;
        if (r.child[0] && r.child[1]) {
            Range *next = r.child[1];
            while (next->child[0])
                next = next->child[0];
            from = next;
            if (next->parent != &r) {
                from = next->parent;
                replace(next->parent, next, next->child[1]);
                next->child[1] = r.child[1], next->child[1]->parent = next;
            }
            next->child[0] = r.child[0], next->child[0]->parent = next;
            replace(r.parent, &r, next);
        } else
            replace(r.parent, &r, r.child[0] ? r.child[0] : r.child[1]);
        balance(from);
        r.child[0] = r.child[1] = r.parent = nullptr;
        r.state = Free;
    }
    /* The first range that ends behind `address` */
    Range *behind(uint64_t address) const noexcept {
        Range *best = nullptr;
        for (Range *r = top_; r;)
            if (r->first + r->bytes > address) best = r, r = r->child[0];
            else r = r->child[1];
        return best;
    }

    void retire_locked(Range &r, uint64_t after) noexcept {
        become(r, Retiring);
        r.after = after;
        if (r.state & kListed) return;
        r.state |= kListed, r.next = nullptr;
        (newest_ ? newest_->next : retired_) = &r;
        newest_ = &r;
    }
    void tell(uint64_t first, uint64_t end) noexcept {
        const uint64_t a = first / kPiece, b = (end + kPiece - 1u) / kPiece;
        uint64_t now = __atomic_load_n(&added_, __ATOMIC_RELAXED), then;
        do {
            const uint64_t x = now & 0xffffffffu, y = now >> 32;
            then = now ? (x < a ? x : a) | (y > b ? y : b) << 32 : a | b << 32;
        } while (!__atomic_compare_exchange_n(&added_, &now, then, true, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
    }

  public:
    /* Gets the first table page. False: no memory, and nothing is left */
    bool init(Os &os, uint32_t pa_bits) noexcept {
        os_ = &os;
        return tables_.init(os, pa_bits);
    }
    uint64_t root() const noexcept { return tables_.root(); }

    /* `r` may be new, or one that came through forgotten(). Busy: something is there that has been freed, and the GPU has not forgotten it yet */
    Error reserve(Range &r, uint64_t first, uint64_t bytes, bool heap, bool page_behind = false) noexcept {
        if (page_behind) bytes += G57_PAGE;
        if (!bytes || (first | bytes) & ((heap ? kPiece : uint64_t{G57_PAGE}) - 1u) || (heap && bytes >= kHeapLimit)) return Error::BadArgument;
        if (first < G57_LOWEST || first >= G57_HIGHEST || bytes > G57_HIGHEST - first) return Error::BadArgument;
        Error e = Error::Ok;
        os_->lock(lock);
        const Range *const there = behind(first);
        if (there && there->first < first + bytes) e = (there->state & kState) == Living ? Error::BadArgument : Error::Busy;
        else {
            r = {};
            r.first = first, r.bytes = bytes, r.heap = heap, r.behind = page_behind ? uint32_t{G57_PAGE} : 0u, r.state = Living;
            insert(r);
        }
        os_->unlock(lock);
        return e;
    }

    /* `pages`: physical addresses of `count` pages of 16 KB for the range from `offset` on, which has none there yet. Memory of a heap comes in whole pieces
     * of 2 MB, one at a time. A heap that was freed can still grow, for the submissions that use it; Closed: not any more. A failure leaves nothing.
     * `behind`: a page that the GPU may only read, for the place behind these */
    Error enter(Range &r, uint64_t offset, const uint64_t *pages, uint32_t count, Access access, const uint64_t *behind = nullptr) noexcept {
        const uint32_t all = count + (behind ? 1u : 0u);
        const uint64_t bytes = uint64_t{all} * G57_PAGE;
        if (!count || offset & (G57_PAGE - 1u)) return Error::BadArgument;
        for (uint32_t i = 0u; i < count; ++i)
            if (!tables_.reachable(pages[i])) return Error::BadArgument;
        if (behind && !tables_.reachable(*behind)) return Error::BadArgument;

        typename Tables<Os>::Stock more[Tables<Os>::kLevels]{};
        typename Tables<Os>::Need need;
        Error e = Error::Ok;
        os_->lock(lock);
        for (;;) { /* again after each time without the lock: others may have used up or brought tables */
            const uint32_t state = r.state & kState;
            if (state != Living && state != Retiring) e = Error::Closed;
            else if (offset > r.bytes || bytes > r.bytes - offset) e = Error::BadArgument;
            else if (r.heap && (offset % kPiece || bytes != kPiece || access != Access::Write)) e = Error::BadArgument;
            else if (!tables_.missing(r.first + offset, all, need)) e = Error::BadArgument;
            if (e != Error::Ok || (need.of[0] <= more[0].count && need.of[1] <= more[1].count)) break;
            os_->unlock(lock);
            for (uint32_t level = 0u; level < Tables<Os>::kLevels && e == Error::Ok; ++level)
                if (!tables_.get(*os_, more[level], level, need.of[level])) e = Error::NoMemory;
            os_->lock(lock);
            if (e != Error::Ok) break;
        }
        if (e != Error::Ok) {
            os_->unlock(lock);
            Tables<Os>::give_back(*os_, more);
            return e;
        }
        /* From here on nothing can fail. The GPU may use an entry as soon as it is written, so there is no way back but retire() */
        const uint64_t va = r.first + offset;
        tables_.take_over(more);
        tables_.claim(va, all);
        r.state |= kSeen;
        const bool few = count <= Tables<Os>::kPiecePages;
        if (!few) {
            r.state += kWriter; /* due() leaves it alone */
            os_->unlock(lock);
        }
        tables_.enter(va, pages, count, access);
        if (behind) tables_.enter(va + uint64_t{count} * G57_PAGE, behind, 1u, Access::Read);
        tell(va, va + bytes); /* after the entries: who is told of them has to find them */
        if (!few) {
            os_->lock(lock);
            r.state -= kWriter;
        }
        const bool late = !few && (r.state & kState) == Retiring;
        os_->unlock(lock);
        if (late) os_->wake_finisher(); /* it may have come by and found the range busy */
        return Error::Ok;
    }

    /* For one that is given up before it had a handle. True: it is gone. False: it had pages, which the GPU may know, even if no honest job does. Then it is
     * retired now, and the object waits for forgotten() like any other */
    [[nodiscard]] bool cancel(Range &r) noexcept {
        os_->lock(lock);
        const bool gone = !(r.state & (kSeen | kListed));
        if (gone) erase(r);
        else retire_locked(r, 0u);
        os_->unlock(lock);
        return gone;
    }
    /* The handle is gone. `after`: the last submission that was accepted. Waits for nothing; the caller wakes the finisher */
    void retire(Range &r, uint64_t after) noexcept {
        os_->lock(lock);
        retire_locked(r, after);
        os_->unlock(lock);
    }
    /* A retired one is living again, as if nothing had happened. False: too late, due() has given it out */
    [[nodiscard]] bool keep(Range &r) noexcept {
        os_->lock(lock);
        const bool good = (r.state & kState) == Retiring;
        if (good) become(r, Living);
        os_->unlock(lock);
        return good;
    }

    /* Finisher. Takes ranges out of the tables that no submission after `done_to` can use, and says what the GPU has to forget: all from `first` to `last`.
     * `list`, by Range::next, goes to forgotten() after that, and until then there is no other. At most 256 of them: call it again until it returns false */
    bool due(uint64_t done_to, uint64_t &first, uint64_t &last, Range *&list) noexcept {
        Range **end = &list;
        uint32_t held = 0u;
        list = nullptr, first = ~0ull, last = 0u;
        const auto pause = [&] { /* others get their turn */
            if (++held % kHold == 0u) os_->unlock(lock), os_->lock(lock);
        };
        os_->lock(lock);
        if (out_) {
            os_->unlock(lock);
            return false;
        }
        out_ = true;
        for (uint32_t n = 0u; n < kBatch && retired_;) {
            Range *const r = retired_;
            const bool kept = (r->state & kState) == Living;
            if (!kept && (r->after > done_to || r->state >= kWriter)) break;
            if (!(retired_ = r->next)) newest_ = nullptr;
            r->next = nullptr, r->state &= ~uint32_t{kListed};
            if (kept) {
                pause();
                continue;
            }
            become(*r, Leaving);
            *end = r, end = &r->next, ++n;
            const uint64_t stop = r->first + r->bytes;
            first = r->first < first ? r->first : first, last = stop - 1u > last ? stop - 1u : last;
            for (uint64_t at = r->first; at < stop; pause())
                at = tables_.remove(at, stop);
        }
        out_ = list != nullptr;
        written();
        os_->unlock(lock);
        return list != nullptr;
    }
    /* Finisher, after the GPU has forgotten that. Addresses and empty tables are free again, and the caller lets go of the objects. Range::next still leads
     * through the list, until a range is reserved again */
    void forgotten(Range *list) noexcept {
        if (!list) return;
        tables_.clean_old();
        for (bool more = true; more;) {
            os_->lock(lock);
            for (uint32_t n = 0u; n < kHold && list; ++n, list = list->next)
                erase(*list);
            more = tables_.reuse(kHold) || list;
            out_ = more;
            os_->unlock(lock);
        }
    }

    /* GPU thread, before a chain starts: what is new since the last time lies within `first` to `last`. Takes no lock */
    bool added(uint64_t &first, uint64_t &last) noexcept {
        if (!__atomic_load_n(&added_, __ATOMIC_RELAXED)) return false;
        const uint64_t all = __atomic_exchange_n(&added_, 0u, __ATOMIC_ACQUIRE);
        if (!all) return false;
        first = (all & 0xffffffffu) * kPiece, last = (all >> 32) * kPiece - 1u;
        return true;
    }
    /* Whether a heap has this address, which of its pieces that is, and whether its memory is there */
    bool heap_at(uint64_t address, Range *&heap, uint32_t &piece, bool &there) noexcept {
        os_->lock(lock);
        Range *const r = behind(address);
        const bool found = r && r->first <= address && r->heap && (r->state & kState) != Leaving;
        if (found) heap = r, piece = uint32_t((address - r->first) / kPiece), there = tables_.full(address);
        os_->unlock(lock);
        return found;
    }

    /* The GPU can't reach it any more, and no other thread uses it: gives all table pages back. Ranges that are left need nothing more from here */
    void destroy() noexcept {
        if (!os_) return;
        tables_.destroy(*os_);
        top_ = retired_ = newest_ = nullptr;
        out_ = false, added_ = 0u;
    }
};

} // namespace astro::g57
