// SPDX-License-Identifier: MIT
/* The numbers by which a program names its objects. Each connection has one table, guarded by its Space::lock. All zeros is an empty one.
 *
 * A handle is a generation and an index, never an address. Freeing raises the generation, so an old handle finds nothing, also when its place has a
 * new object. A place whose generations are used up stays empty for good. */
#pragma once
#include "g57_types.hpp"

namespace astro::g57 {

struct Block {
    void *memory;
    uint64_t bytes;
};

class Handles {
    struct Place {
        Object *object;
        uint32_t generation, next; /* of a free place: the next free one + 1 */
    };
    static constexpr uint32_t kFewest = 64u, kMost = 65536u, kLastGeneration = 0xffffu;
    Place *place_;
    uint32_t places_, begun_; /* those from begun_ on were never used */
    uint32_t free_, count_;   /* first free one + 1 */
    bool shut_;

    Place *find(uint32_t handle) const noexcept {
        const uint32_t n = handle & 0xffffu;
        return n < begun_ && place_[n].object && place_[n].generation == handle >> 16 ? &place_[n] : nullptr;
    }
    Object *empty(Place &p) noexcept {
        Object *const o = p.object;
        p.object = nullptr;
        --count_;
        if (p.generation++ < kLastGeneration) p.next = free_, free_ = uint32_t(&p - place_) + 1u;
        return o;
    }

  public:
    uint32_t count() const noexcept { return count_; }

    /* The object's first reference goes to the handle. NoMemory: there is no place, grow() first */
    Error add(Object &o, uint32_t &handle) noexcept {
        if (shut_) return Error::Closed;
        uint32_t n;
        if (free_)
            n = free_ - 1u, free_ = place_[n].next;
        else if (begun_ < places_)
            n = begun_++, place_[n].generation = 1u;
        else
            return places_ == kMost ? Error::NoResources : Error::NoMemory;
        place_[n].object = &o;
        ++count_;
        handle = place_[n].generation << 16 | n;
        return Error::Ok;
    }
    /* With a reference for the caller */
    Object *take(uint32_t handle, Kind kind) const noexcept {
        const Place *const p = shut_ ? nullptr : find(handle);
        if (!p || p->object->kind != kind) return nullptr;
        retain(*p->object);
        return p->object;
    }
    /* The handle's reference is then the caller's */
    Object *remove(uint32_t handle) noexcept {
        Place *const p = find(handle);
        return p ? empty(*p) : nullptr;
    }
    /* From here on nothing is added or taken, so what comes too late can't stay behind. What is there still goes by remove() and any() */
    void close() noexcept { shut_ = true; }
    /* One after the other, as remove(). Only after close() */
    Object *any() noexcept {
        while (shut_ && begun_)
            if (Place &p = place_[--begun_]; p.object) return empty(p);
        return nullptr;
    }

    /* What grow() wants, zeroed. The caller gets it without the lock */
    uint64_t wants() const noexcept { return sizeof(Place) * (places_ ? places_ * 2u : kFewest); }
    /* Gives back what is not needed: the old table, or the new one if another thread was faster */
    Block grow(Block fresh) noexcept {
        if (shut_ || places_ == kMost || fresh.bytes != wants()) return fresh;
        Place *const to = static_cast<Place *>(fresh.memory);
        for (uint32_t n = 0u; n < begun_; ++n)
            to[n] = place_[n];
        const Block old{place_, sizeof(Place) * places_};
        place_ = to;
        places_ = uint32_t(fresh.bytes / sizeof(Place));
        return old;
    }
    /* After any() has found nothing more */
    Block last() noexcept {
        const Block old{place_, sizeof(Place) * places_};
        place_ = nullptr;
        places_ = begun_ = free_ = 0u;
        return old;
    }
};

/* No lock held. On an error the object is still the caller's */
template <class Os, class Lock> Error add_handle(Os &os, Lock &lock, Handles &handles, Object &o, uint32_t &handle) noexcept {
    for (;;) {
        os.lock(lock);
        const Error e = handles.add(o, handle);
        const uint64_t bytes = handles.wants();
        os.unlock(lock);
        if (e != Error::NoMemory) return e;
        Block b{os.allocate(bytes), bytes};
        if (!b.memory) return e;
        os.lock(lock);
        b = handles.grow(b);
        os.unlock(lock);
        if (b.memory) os.release(b.memory, b.bytes);
    }
}

/* Nobody else has the table any more */
template <class Os> void free_handles(Os &os, Handles &handles) noexcept {
    const Block b = handles.last();
    if (b.memory) os.release(b.memory, b.bytes);
}

} // namespace astro::g57
