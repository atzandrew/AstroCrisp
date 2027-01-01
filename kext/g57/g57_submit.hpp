// SPDX-License-Identifier: MIT
/* What programs ask for, checked before anything happens. Nothing in a request is believed: counts, sizes, handles and reserved fields are looked at
 * here, once, in the kernel's own copy. What a chain or a shader does is not checked; it only reaches the program's own addresses. */
#pragma once
#include "g57_objects.hpp"

namespace astro::g57 {

inline constexpr uint64_t kHeapPiece = 2u << 20, kChainAlign = 128u;
inline constexpr uint64_t kSmallestRequest = sizeof(g57_submit);
inline constexpr uint64_t kLargestRequest = sizeof(g57_submit) + G57_ITEMS * sizeof(g57_item) + 2u * G57_POINTS * sizeof(g57_point) +
                                            G57_SURFACES * sizeof(g57_surface) + G57_RANGES * sizeof(g57_range);

/* The small calls */

inline Error allowed(uint32_t rights, uint32_t call) noexcept {
    if (call >= G57_CALLS) return Error::BadArgument;
    return (rights == G57_MEASURE) == (call == G57_COUNTERS) ? Error::Ok : Error::NotAllowed;
}
/* Scalars have 64 bits. A handle with more than 32 is wrong, and not another one */
inline bool narrow(uint64_t scalar, uint32_t &out) noexcept {
    out = uint32_t(scalar);
    return scalar == out;
}
inline Error check_place(uint64_t address, uint64_t bytes, uint64_t unit = G57_PAGE) noexcept {
    if ((address | bytes) % unit || !bytes || address < G57_LOWEST || address >= G57_HIGHEST) return Error::BadArgument;
    return bytes <= G57_HIGHEST - address ? Error::Ok : Error::BadArgument;
}
inline Error check_memory(const g57_memory &in, uint64_t largest) noexcept {
    if (in.kind > G57_CODE || in.cpu > G57_WRITE_COMBINED) return Error::BadArgument;
    const Error e = check_place(in.address, in.bytes);
    return e == Error::Ok && in.bytes > largest ? Error::NoResources : e;
}
/* The size is the surface's own: check_place() once it is known */
inline Error check_surface_memory(const g57_surface_memory &in) noexcept {
    return in.surface && in.writes <= 1u ? check_place(in.address, G57_PAGE) : Error::BadArgument;
}
inline Error check_heap(const g57_heap &in) noexcept {
    return in.bytes >> 32 ? Error::BadArgument : check_place(in.address, in.bytes, kHeapPiece);
}
inline Error check_queue(uint32_t rights, uint64_t priority) noexcept {
    if (priority > G57_HIGHEST_PRIORITY) return Error::BadArgument;
    return priority == G57_HIGHEST_PRIORITY && rights != G57_DISPLAY ? Error::NotAllowed : Error::Ok;
}
inline Error check_import(const g57_import &in, uint64_t largest) noexcept {
    if (in.zero || in.writes > 1u || !in.cpu || in.cpu % G57_PAGE || in.cpu > ~in.bytes) return Error::BadArgument;
    const Error e = check_place(in.address, in.bytes);
    return e == Error::Ok && in.bytes > largest ? Error::NoResources : e;
}
/* A surface's pages belong to all who have it, and IOSurface has a state of its own for them. Imported ones are the program's own */
inline Error check_purge(const Memory &m, uint64_t state) noexcept {
    if (state > G57_PURGE_EMPTY) return Error::BadArgument;
    return (m.surface || m.imported) && state != G57_PURGE_ASK ? Error::NotAllowed : Error::Ok;
}

template <class Os> void drop_points(Os &os, const Point *p, uint32_t n) noexcept {
    for (uint32_t i = 0u; i < n; ++i)
        if (p[i].timeline) release(os, p[i].timeline->object);
}
/* Takes a reference on each. A queue comes as a Timeline *, and its Object::kind says so */
template <class Os, class Lock> Error read_wait(Os &os, Handles &handles, Lock &lock, const g57_wait &in, Point *out) noexcept {
    const uint32_t n = in.points;
    if (!n || n > G57_WAIT_POINTS || in.all > 1u) return Error::BadArgument;
    for (uint32_t i = 0u; i < n; ++i)
        if (in.point[i].kind > G57_ADMITTED) return Error::BadArgument;
    bool good = true;
    os.lock(lock);
    for (uint32_t i = 0u; i < n; ++i) {
        const bool admitted = in.point[i].kind == G57_ADMITTED; /* which only a queue has */
        Object *o = admitted ? nullptr : handles.take(in.point[i].timeline, Kind::Timeline);
        if (!o) o = handles.take(in.point[i].timeline, Kind::Queue);
        out[i] = {reinterpret_cast<Timeline *>(o), in.point[i].value, admitted};
        good &= o != nullptr;
    }
    os.unlock(lock);
    if (good) return Error::Ok;
    drop_points(os, out, n);
    return Error::NoHandle;
}

/* Submissions */

namespace request {
/* One element of the request. It may lie anywhere, also not aligned */
template <class T> T at(const uint8_t *list, uint32_t n) noexcept {
    T v;
    __builtin_memcpy(&v, list + n * sizeof(T), sizeof v);
    return v;
}
inline bool chain(uint64_t address) noexcept { return address % kChainAlign == 0u && address >= G57_LOWEST && address < G57_HIGHEST; }
inline bool access(uint32_t a) noexcept { return a && a <= (G57_READS | G57_WRITES); }

/* `n` is its place. Chains are not looked up: a wrong one faults in the program's own space */
inline bool item(const g57_item &i, uint32_t n) noexcept {
    if (i.zero || i.flags & ~uint32_t{G57_AFTER_EARLIER} || i.after >> n) return false;
    if (i.kind == G57_COMPUTE) return chain(i.first) && !i.fragment && !i.heap;
    return i.kind == G57_PASS && chain(i.fragment) && (i.first ? chain(i.first) && i.heap : !i.heap);
}

/* A heap sort, as a program chooses the order and the time must not depend on it */
template <class T, class Less> void sort(T *list, uint32_t n, Less less) noexcept {
    const auto sink = [&](uint32_t at, uint32_t end) noexcept {
        const T v = list[at];
        for (uint32_t k; (k = 2u * at + 1u) < end; list[at] = list[k], at = k) {
            if (k + 1u < end && less(list[k], list[k + 1u])) ++k;
            if (!less(v, list[k])) break;
        }
        list[at] = v;
    };
    for (uint32_t i = n / 2u; i--;)
        sink(i, n);
    while (n > 1u) {
        const T v = list[--n];
        list[n] = list[0], list[0] = v;
        sink(0u, n);
    }
}
} // namespace request

/* All that the GPU has used. Without a lock */
template <class Os> void let_go(Os &os, Submission &s) noexcept {
    for (uint32_t i = 0u; i < s.items; ++i)
        if (s.item[i].heap) release(os, s.item[i].heap->object);
    drop_points(os, s.wait, s.waits);
    for (uint32_t i = 0u; i < s.surfaces; ++i)
        if (s.surface[i].memory) release(os, s.surface[i].memory->object);
    for (uint32_t i = 0u; i < s.ranges; ++i)
        if (s.range[i].memory) release(os, s.range[i].memory->object);
    s.items = s.waits = s.surfaces = s.ranges = 0u;
}
/* Gives references and memory back. Without a lock. Also for one that is only half made */
template <class Os> void drop_submission(Os &os, Submission *s) noexcept {
    let_go(os, *s);
    drop_points(os, s->signal, s->signals);
    if (s->queue) release(os, s->queue->object);
    os.release(s, s->bytes);
}

/* `copy` is the kernel's own, as the program can change its memory at any time. Afterwards every surface is in the list once, and no two ranges
 * overlap, so a submission never waits for itself, and its cache work is at most its memory once */
template <class Os, class Lock>
Error read_submission(Os &os, Handles &handles, Lock &lock, Connection &connection, const void *copy, uint64_t bytes, Submission *&out) noexcept {
    using namespace request;
    out = nullptr;
    if (bytes < kSmallestRequest) return Error::BadArgument;
    const auto *const base = static_cast<const uint8_t *>(copy);
    const auto h = at<g57_submit>(base, 0u);
    if (h.version != G57_VERSION || h.flags & ~uint32_t{G57_CONTINUES} || h.items > G57_ITEMS || h.waits > G57_POINTS || h.signals > G57_POINTS || h.surfaces > G57_SURFACES ||
        h.ranges > G57_RANGES)
        return Error::BadArgument;
    /* The counts are small now, so nothing overflows. Pointers only after the size is right */
    const uint64_t waits_at = sizeof h + h.items * sizeof(g57_item), surfaces_at = waits_at + (h.waits + h.signals) * sizeof(g57_point);
    const uint64_t ranges_at = surfaces_at + h.surfaces * sizeof(g57_surface);
    if (bytes != ranges_at + h.ranges * sizeof(g57_range)) return Error::BadArgument;
    const uint8_t *const items = base + sizeof h, *const points = base + waits_at, *const surfaces = base + surfaces_at, *const ranges = base + ranges_at;

    for (uint32_t i = 0u; i < h.items; ++i)
        if (!item(at<g57_item>(items, i), i)) return Error::BadArgument;
    for (uint32_t i = 0u; i < h.waits + h.signals; ++i)
        if (at<g57_point>(points, i).kind != G57_REACHED) return Error::BadArgument;
    for (uint32_t i = 0u; i < h.surfaces; ++i)
        if (!access(at<g57_surface>(surfaces, i).access)) return Error::BadArgument;
    for (uint32_t i = 0u; i < h.ranges; ++i)
        if (const auto r = at<g57_range>(ranges, i); !access(r.access) || !r.bytes) return Error::BadArgument;

    const uint64_t size = sizeof(Submission) + h.items * sizeof(Item) + (h.waits + h.signals) * sizeof(Point) + h.surfaces * sizeof(SurfaceUse) +
                          h.ranges * sizeof(CacheRange);
    auto *const s = static_cast<Submission *>(os.allocate(size));
    if (!s) return Error::NoMemory;
    s->bytes = size;
    s->continues = h.flags & G57_CONTINUES;
    s->connection = &connection;
    s->items = h.items, s->waits = h.waits, s->signals = h.signals, s->surfaces = h.surfaces, s->ranges = h.ranges;
    s->item = reinterpret_cast<Item *>(s + 1);
    s->wait = reinterpret_cast<Point *>(s->item + h.items);
    s->signal = s->wait + h.waits;
    s->surface = reinterpret_cast<SurfaceUse *>(s->signal + h.signals);
    s->range = reinterpret_cast<CacheRange *>(s->surface + h.surfaces);

    /* All handles at one moment. What is not found stays 0 */
    bool found = true;
    const auto take = [&](uint32_t handle, Kind kind) noexcept {
        Object *const o = handles.take(handle, kind);
        found &= o != nullptr;
        return o;
    };
    os.lock(lock);
    s->queue = reinterpret_cast<Queue *>(take(h.queue, Kind::Queue));
    for (uint32_t i = 0u; i < h.items; ++i) {
        const auto in = at<g57_item>(items, i);
        Item &to = s->item[i];
        to.kind = uint8_t(in.kind);
        to.after_earlier = in.flags & G57_AFTER_EARLIER;
        to.first = in.first, to.fragment = in.fragment, to.after = in.after;
        if (in.heap) to.heap = reinterpret_cast<Heap *>(take(in.heap, Kind::Heap));
    }
    for (uint32_t i = 0u; i < h.waits + h.signals; ++i) {
        const auto in = at<g57_point>(points, i);
        Object *o = i < h.waits ? handles.take(in.timeline, Kind::Queue) : nullptr;
        if (!o) o = take(in.timeline, Kind::Timeline);
        s->wait[i] = {reinterpret_cast<Timeline *>(o), in.value, false};
    }
    for (uint32_t i = 0u; i < h.surfaces; ++i) {
        const auto in = at<g57_surface>(surfaces, i);
        s->surface[i].memory = reinterpret_cast<Memory *>(take(in.handle, Kind::Memory));
        s->surface[i].access = in.access;
    }
    for (uint32_t i = 0u; i < h.ranges; ++i) {
        const auto in = at<g57_range>(ranges, i);
        s->range[i] = {reinterpret_cast<Memory *>(take(in.handle, Kind::Memory)), in.offset, in.bytes, in.access};
    }
    os.unlock(lock);

    Error e = found ? Error::Ok : Error::NoHandle;
    const auto may = [](const Memory &m, uint32_t access) noexcept { return !(access & G57_WRITES) || m.gpu_writes; };
    for (uint32_t i = 0u; i < h.waits && e == Error::Ok; ++i) /* its own queue would never get there */
        if (&s->wait[i].timeline->object == &s->queue->object) e = Error::BadArgument;
    for (uint32_t i = 0u; i < h.surfaces && e == Error::Ok; ++i) {
        const Memory &m = *s->surface[i].memory;
        if (!m.surface)
            e = Error::BadArgument;
        else if (!may(m, s->surface[i].access))
            e = Error::NotAllowed;
    }
    for (uint32_t i = 0u; i < h.ranges && e == Error::Ok; ++i) {
        const CacheRange &r = s->range[i];
        if (r.memory->cpu != G57_CACHED || r.offset > r.memory->range.size() || r.bytes > r.memory->range.size() - r.offset)
            e = Error::BadArgument;
        else if (!may(*r.memory, r.access))
            e = Error::NotAllowed;
    }
    if (e != Error::Ok) {
        drop_submission(os, s);
        return e;
    }

    /* One surface can be there by several handles */
    for (uint32_t i = 0u; i < h.surfaces; ++i)
        s->surface[i].surface = s->surface[i].memory->surface;
    sort(s->surface, h.surfaces, [](const SurfaceUse &a, const SurfaceUse &b) noexcept { return a.surface < b.surface; });
    s->surfaces = 0u;
    for (uint32_t i = 0u; i < h.surfaces; ++i) {
        const SurfaceUse u = s->surface[i];
        SurfaceUse *const last = s->surfaces ? &s->surface[s->surfaces - 1u] : nullptr;
        if (last && last->surface == u.surface) {
            last->access |= u.access;
            release(os, u.memory->object);
        } else {
            SurfaceUse &to = s->surface[s->surfaces++];
            to = u;
            to.submission = s;
        }
    }
    sort(s->range, h.ranges, [](const CacheRange &a, const CacheRange &b) noexcept { return a.memory != b.memory ? a.memory < b.memory : a.offset < b.offset; });
    s->ranges = 0u;
    for (uint32_t i = 0u; i < h.ranges; ++i) {
        const CacheRange r = s->range[i];
        CacheRange *const last = s->ranges ? &s->range[s->ranges - 1u] : nullptr;
        if (last && last->memory == r.memory && r.offset <= last->offset + last->bytes) {
            const uint64_t end = r.offset + r.bytes;
            if (end > last->offset + last->bytes) last->bytes = end - last->offset;
            last->access |= r.access;
            release(os, r.memory->object);
        } else {
            s->range[s->ranges++] = r;
        }
    }
    out = s;
    return Error::Ok;
}

} // namespace astro::g57
