// SPDX-License-Identifier: MIT
/* Handles and the checks of requests: each rule with a good and a bad request, each allocation failing in turn, references balanced, threads.
 * test.sh runs it with AddressSanitizer, and the part with threads once more as -DTHREADS with ThreadSanitizer. `short`: threads for a moment only. */
#include "../g57_submit.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <random>
#include <set>
#include <thread>
#include <vector>

using namespace astro::g57;

static int checks, wrong;
#define CHECK(x) (++checks, (x) ? void() : (++wrong, void(printf("%s:%d: %s\n", __FILE__, __LINE__, #x))))
[[noreturn]] static void die(const char *why) { fprintf(stderr, "calls_test: %s\n", why), abort(); }

static thread_local int held;
struct TestOs {
    using Lock = std::mutex;
    std::atomic<int64_t> bytes{}, blocks{}, destroyed{};
    std::atomic<int> fail_at{-1}; /* this many allocations still work */
    std::atomic<int> allocations{};

    void lock(Lock &l) noexcept { l.lock(), ++held; }
    void unlock(Lock &l) noexcept { --held, l.unlock(); }
    void *allocate(uint64_t n) noexcept {
        if (held) die("memory wanted with a lock held");
        ++allocations;
        if (fail_at >= 0 && fail_at-- == 0) return fail_at = -1, nullptr;
        bytes += int64_t(n), ++blocks;
        return calloc(1, n);
    }
    void release(void *p, uint64_t n) noexcept {
        if (held) die("memory given back with a lock held");
        bytes -= int64_t(n), --blocks;
        free(p);
    }
    void destroy(Object &o) noexcept {
        if (held) die("an object destroyed with a lock held");
        if (o.references) die("an object destroyed with references");
        ++destroyed;
        switch (o.kind) {
        case Kind::Memory: return delete reinterpret_cast<Memory *>(&o);
        case Kind::Heap: return delete reinterpret_cast<Heap *>(&o);
        case Kind::Queue: return delete reinterpret_cast<Queue *>(&o);
        case Kind::Timeline: return delete reinterpret_cast<Timeline *>(&o);
        case Kind::None: die("an object of no kind destroyed");
        }
    }
};

template <class T> static T *make(Kind kind) {
    T *const t = new T{};
    t->object = {1u, kind};
    return t;
}

/* A connection with a few objects, and a request that is right */
struct Bench {
    TestOs os;
    std::mutex lock;
    Handles handles{};
    Connection connection{};
    uint32_t queue, queue2, heap, heap2, timeline, timeline2, data, data2, tables, combined, shown, shown2, looked;
    Surface surface{}, other{};
    std::vector<Object *> all;

    uint32_t add(Object &o) {
        uint32_t h = 0u;
        if (add_handle(os, lock, handles, o, h) != Error::Ok) die("no handle");
        all.push_back(&o);
        return h;
    }
    uint32_t memory(uint64_t bytes, uint8_t cpu, bool writes, Surface *s = nullptr) {
        Memory *const m = make<Memory>(Kind::Memory);
        m->range.bytes = bytes, m->cpu = cpu, m->gpu_writes = writes, m->surface = s;
        return add(m->object);
    }
    uint32_t add_surface(Surface *s) { return memory(1u << 20, G57_CACHED, true, s); }
    Bench() {
        queue = add(make<Queue>(Kind::Queue)->object);
        heap = add(make<Heap>(Kind::Heap)->object), heap2 = add(make<Heap>(Kind::Heap)->object);
        timeline = add(make<Timeline>(Kind::Timeline)->object), timeline2 = add(make<Timeline>(Kind::Timeline)->object);
        data = memory(1u << 20, G57_CACHED, true), data2 = memory(1u << 20, G57_CACHED, true);
        tables = memory(1u << 20, G57_CACHED, false);
        combined = memory(1u << 20, G57_WRITE_COMBINED, true);
        shown = memory(1u << 20, G57_CACHED, true, &surface), shown2 = memory(1u << 20, G57_CACHED, true, &surface);
        looked = memory(1u << 20, G57_CACHED, false, &other);
        queue2 = add(make<Queue>(Kind::Queue)->object);
    }
    bool balanced() const {
        for (const Object *o : all)
            if (o->references != 1u) return false;
        return true;
    }
    void close() {
        uint32_t n = 0u;
        handles.close();
        for (;; ++n) {
            os.lock(lock);
            Object *const o = handles.any();
            os.unlock(lock);
            if (!o) break;
            release(os, *o);
        }
        CHECK(n == all.size() && handles.count() == 0u);
        free_handles(os, handles);
        CHECK(!os.bytes && !os.blocks && os.destroyed == int64_t(all.size()));
    }
    template <class T> T *object(uint32_t handle) const { return reinterpret_cast<T *>(all[handle & 0xffffu]); }
};

struct Request {
    g57_submit head{G57_VERSION, 0, 0, 0, 0, 0, 0, 0};
    std::vector<g57_item> items;
    std::vector<g57_point> waits, signals;
    std::vector<g57_surface> surfaces;
    std::vector<g57_range> ranges;
    int64_t longer = 0; /* than it should be */
    bool counted = true;

    std::vector<uint8_t> bytes() const {
        g57_submit h = head;
        if (counted) {
            h.items = uint32_t(items.size()), h.waits = uint32_t(waits.size()), h.signals = uint32_t(signals.size());
            h.surfaces = uint32_t(surfaces.size()), h.ranges = uint32_t(ranges.size());
        }
        std::vector<uint8_t> b;
        const auto put = [&b](const void *p, size_t n) { b.insert(b.end(), static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n); };
        put(&h, sizeof h);
        put(items.data(), items.size() * sizeof(g57_item));
        put(waits.data(), waits.size() * sizeof(g57_point));
        put(signals.data(), signals.size() * sizeof(g57_point));
        put(surfaces.data(), surfaces.size() * sizeof(g57_surface));
        put(ranges.data(), ranges.size() * sizeof(g57_range));
        b.resize(size_t(int64_t(b.size()) + longer));
        return b;
    }
};

static constexpr uint64_t kChain = 1ull << 32;
static Request good(const Bench &b) {
    Request r;
    r.head.queue = b.queue;
    r.items = {{G57_PASS, 0, b.heap, 0, kChain, kChain + 128, 0}, {G57_COMPUTE, G57_AFTER_EARLIER, 0, 0, kChain + 256, 0, 1}, {G57_PASS, 0, 0, 0, 0, kChain, 3}};
    r.waits = {{b.timeline, 0, 5}};
    r.signals = {{b.timeline, 0, 6}, {b.timeline2, 0, ~0ull}};
    r.surfaces = {{b.shown, G57_WRITES}, {b.looked, G57_READS}};
    r.ranges = {{b.data, G57_READS, 0, 100}, {b.tables, G57_READS, 16384, 64}, {b.data, G57_WRITES, 4096, (1u << 20) - 4096}};
    return r;
}

/* Exactly as long as the request, so that the sanitizer sees a look behind it. Odd places too */
static Error read(Bench &b, const std::vector<uint8_t> &bytes, Submission *&s, size_t shift = 0) {
    uint8_t *const copy = static_cast<uint8_t *>(malloc(bytes.size() + shift));
    if (!bytes.empty()) memcpy(copy + shift, bytes.data(), bytes.size());
    const Error e = read_submission(b.os, b.handles, b.lock, b.connection, copy + shift, bytes.size(), s);
    free(copy);
    return e;
}

static void expect(Bench &b, const char *name, Error want, const std::function<void(Request &)> &change,
                   const std::function<bool(const Submission &)> &look = {}) {
    Request r = good(b);
    change(r);
    const auto bytes = r.bytes();
    const int64_t before = b.os.bytes;
    Submission *s = reinterpret_cast<Submission *>(8);
    const Error e = read(b, bytes, s);
    bool ok = e == want && (e == Error::Ok) == (s != nullptr);
    if (e == Error::Ok && s) {
        ok &= !look || look(*s);
        ok &= b.os.bytes == before + int64_t(s->bytes);
        drop_submission(b.os, s);
    }
    ok &= b.os.bytes == before && b.balanced() && !held;
    /* And without memory: never anything but the same answer or NoMemory, and nothing left */
    b.os.fail_at = 0;
    const Error f = read(b, bytes, s);
    b.os.fail_at = -1;
    ok &= (f == Error::NoMemory || f == want) && f != Error::Ok && !s && b.os.bytes == before && b.balanced();
    ++checks;
    if (!ok) ++wrong, printf("request \"%s\": %u, expected %u%s\n", name, uint32_t(e), uint32_t(want), e == want ? ", but the rest is wrong" : "");
}

#ifndef THREADS
static void requests() {
    Bench b;
    const auto Ok = Error::Ok, Bad = Error::BadArgument, None = Error::NoHandle, Not = Error::NotAllowed;
    using R = Request &;
    using S = const Submission &;

    expect(b, "right", Ok, [](R) {}, [&](S s) {
        const Item *i = s.item;
        bool ok = s.connection == &b.connection && s.queue == b.object<Queue>(b.queue) && s.state == SubmissionState::New && !s.clean_late && !s.number && !s.continues;
        ok &= s.items == 3 && s.waits == 1 && s.signals == 2 && s.surfaces == 2 && s.ranges == 3;
        ok &= i[0].kind == G57_PASS && i[0].heap == b.object<Heap>(b.heap) && i[0].first == kChain && i[0].fragment == kChain + 128 && !i[0].after && !i[0].after_earlier;
        ok &= i[1].kind == G57_COMPUTE && !i[1].heap && i[1].first == kChain + 256 && i[1].after == 1 && i[1].after_earlier && i[2].after == 3 && !i[2].first;
        ok &= i[0].state == ItemState::Blocked && !i[0].head && !i[0].stopped;
        ok &= s.wait[0].timeline == b.object<Timeline>(b.timeline) && s.wait[0].value == 5;
        ok &= s.signal[0].timeline == b.object<Timeline>(b.timeline) && s.signal[0].value == 6 && s.signal[1].value == ~0ull;
        ok &= s.surface[0].surface == &b.surface && s.surface[0].submission == &s && s.surface[0].access == G57_WRITES;
        ok &= s.surface[1].surface == &b.other && s.surface[1].access == G57_READS;
        return ok && s.queue->object.references == 2 && s.wait[0].timeline->object.references == 3 && b.object<Object>(b.data)->references == 3;
    });
    {
        Submission *s;
        CHECK(read(b, good(b).bytes(), s, 1) == Ok);
        drop_submission(b.os, s);
    }

    /* Head and sizes */
    for (size_t n = 0; n < sizeof(g57_submit); ++n) {
        Submission *s;
        CHECK(read(b, std::vector<uint8_t>(n), s) == Bad && !s);
    }
    expect(b, "version 0", Bad, [](R r) { r.head.version = 0; });
    expect(b, "the version before", Bad, [](R r) { r.head.version = G57_VERSION - 1; });
    expect(b, "next version", Bad, [](R r) { r.head.version = G57_VERSION + 1; });
    expect(b, "a further part", Ok, [](R r) { r.head.flags = G57_CONTINUES; }, [](S s) { return s.continues; });
    for (const uint32_t flags : {2u, 3u, 1u << 31}) expect(b, "unknown flags in the head", Bad, [=](R r) { r.head.flags = flags; });
    expect(b, "a byte short", Bad, [](R r) { r.longer = -1; });
    expect(b, "a byte long", Bad, [](R r) { r.longer = 1; });
    expect(b, "no ranges behind the count", Bad, [](R r) { r.counted = false, r.head.ranges = 1, r.items = {}, r.waits = r.signals = {}, r.surfaces = {}, r.ranges = {}; });
    expect(b, "nothing at all", Ok, [](R r) { r.items = {}, r.waits = r.signals = {}, r.surfaces = {}, r.ranges = {}; }, [](S s) { return !s.items && s.bytes == sizeof s; });
    /* Counts whose product is small again in 32 bits */
    for (const uint32_t n : {0x80000000u, 0x20000000u, 0x66666667u, 0xffffffffu})
        for (int which = 0; which < 5; ++which)
            expect(b, "a huge count", Bad, [=](R r) {
                r = {}, r.counted = false;
                (&r.head.items)[which] = n;
            });
    const auto many = [&](R r, size_t items, size_t waits, size_t signals, size_t surfaces, size_t ranges) {
        r.items.assign(items, {G57_COMPUTE, 0, 0, 0, kChain, 0, 0});
        r.waits.assign(waits, {b.timeline, 0, 1}), r.signals.assign(signals, {b.timeline, 0, 1});
        r.surfaces.assign(surfaces, {b.shown, G57_READS}), r.ranges.assign(ranges, {b.data, G57_READS, 0, 1});
    };
    expect(b, "all lists full", Ok, [&](R r) { many(r, 64, 32, 32, 256, 1024); if (r.bytes().size() != kLargestRequest) die("kLargestRequest"); },
           [](S s) { return s.items == 64 && s.waits == 32 && s.signals == 32 && s.surfaces == 1 && s.ranges == 1; });
    expect(b, "65 items", Bad, [&](R r) { many(r, 65, 0, 0, 0, 0); });
    expect(b, "33 waits", Bad, [&](R r) { many(r, 1, 33, 0, 0, 0); });
    expect(b, "33 signals", Bad, [&](R r) { many(r, 1, 0, 33, 0, 0); });
    expect(b, "257 surfaces", Bad, [&](R r) { many(r, 1, 0, 0, 257, 0); });
    expect(b, "1025 ranges", Bad, [&](R r) { many(r, 1, 0, 0, 0, 1025); });

    /* Items */
    const auto item = [&](const char *name, Error want, g57_item i) { expect(b, name, want, [=](R r) { r.items[2] = i; }); };
    const uint64_t c = kChain;
    item("pass", Ok, {G57_PASS, 1, b.heap, 0, c, c, 3});
    item("kind 0", Bad, {0, 0, 0, 0, c, 0, 0});
    item("kind 3", Bad, {3, 0, 0, 0, c, 0, 0});
    item("unknown flag", Bad, {G57_COMPUTE, 2, 0, 0, c, 0, 0});
    item("highest flag", Bad, {G57_COMPUTE, 1u << 31, 0, 0, c, 0, 0});
    item("reserved in an item", Bad, {G57_COMPUTE, 0, 0, 1, c, 0, 0});
    item("compute without a chain", Bad, {G57_COMPUTE, 0, 0, 0, 0, 0, 0});
    item("compute with pixels", Bad, {G57_COMPUTE, 0, 0, 0, c, c, 0});
    item("compute with a heap", Bad, {G57_COMPUTE, 0, b.heap, 0, c, 0, 0});
    item("pass without pixels", Bad, {G57_PASS, 0, b.heap, 0, c, 0, 0});
    item("vertices without a heap", Bad, {G57_PASS, 0, 0, 0, c, c, 0});
    item("heap without vertices", Bad, {G57_PASS, 0, b.heap, 0, 0, c, 0});
    item("after itself", Bad, {G57_COMPUTE, 0, 0, 0, c, 0, 4});
    item("after a later one", Bad, {G57_COMPUTE, 0, 0, 0, c, 0, 1ull << 63});
    expect(b, "the first after itself", Bad, [](R r) { r.items[0].after = 1; });
    expect(b, "the last after all others", Ok, [&](R r) { many(r, 64, 0, 0, 0, 0), r.items[63].after = ~0ull >> 1; });
    expect(b, "the last after itself", Bad, [&](R r) { many(r, 64, 0, 0, 0, 0), r.items[63].after = 1ull << 63; });
    item("lowest chain", Ok, {G57_COMPUTE, 0, 0, 0, G57_LOWEST, 0, 0});
    item("chain too low", Bad, {G57_COMPUTE, 0, 0, 0, G57_LOWEST - 128, 0, 0});
    item("highest chain", Ok, {G57_COMPUTE, 0, 0, 0, G57_HIGHEST - 128, 0, 0});
    item("chain too high", Bad, {G57_COMPUTE, 0, 0, 0, G57_HIGHEST, 0, 0});
    item("chain far too high", Bad, {G57_COMPUTE, 0, 0, 0, ~127ull, 0, 0});
    item("crooked chain", Bad, {G57_COMPUTE, 0, 0, 0, c + 64, 0, 0});
    item("crooked vertices", Bad, {G57_PASS, 0, b.heap, 0, c + 1, c, 0});
    item("crooked pixels", Bad, {G57_PASS, 0, b.heap, 0, c, c + 1, 0});
    expect(b, "one heap in three passes", Ok, [&](R r) { r.items.assign(3, {G57_PASS, 0, b.heap, 0, c, c, 0}); },
           [&](S s) { return s.item[0].heap == s.item[2].heap && s.item[0].heap->object.references == 4; });

    /* Kinds of handles, each place */
    const uint32_t wrongs[] = {0u, 1u, b.queue + (1u << 16), 0xffffffffu, 0x0001ffffu, uint32_t(b.all.size()) | 1u << 16};
    const auto handle = [&](const char *name, std::initializer_list<uint32_t> others, const std::function<void(R, uint32_t)> &set) {
        for (const uint32_t h : wrongs)
            if (strcmp(name, "heap") || h) expect(b, name, None, [&](R r) { set(r, h); });
        for (const uint32_t h : others)
            expect(b, name, None, [&](R r) { set(r, h); });
    };
    handle("queue", {b.heap, b.timeline, b.data}, [](R r, uint32_t h) { r.head.queue = h; });
    handle("heap", {b.queue, b.timeline, b.data}, [](R r, uint32_t h) { r.items[0].heap = h; });
    handle("wait", {b.heap, b.data}, [](R r, uint32_t h) { r.waits[0].timeline = h; });
    handle("signal", {b.queue, b.heap, b.data}, [](R r, uint32_t h) { r.signals[1].timeline = h; });
    handle("surface", {b.queue, b.heap, b.timeline}, [](R r, uint32_t h) { r.surfaces[1].handle = h; });
    handle("range", {b.queue, b.heap, b.timeline}, [](R r, uint32_t h) { r.ranges[2].handle = h; });
    expect(b, "a wait for an admission", Bad, [&](R r) { r.waits[0] = {b.queue2, G57_ADMITTED, 1}; });
    expect(b, "an unknown kind of point", Bad, [](R r) { r.waits[0].kind = 2; });
    expect(b, "a kind in a signal", Bad, [](R r) { r.signals[1].kind = 1; });
    expect(b, "a wait for another queue", Ok, [&](R r) { r.waits.push_back({b.queue2, 0, 7}); }, [&](S s) {
        return s.waits == 2 && s.wait[1].timeline->object.kind == Kind::Queue && &s.wait[1].timeline->object == b.object<Object>(b.queue2) && s.wait[1].value == 7 && !s.wait[1].admitted;
    });
    expect(b, "a wait for its own queue", Bad, [&](R r) { r.waits.push_back({b.queue, 0, 0}); });

    /* Surfaces */
    expect(b, "memory that is no surface", Bad, [&](R r) { r.surfaces[1].handle = b.data; });
    expect(b, "surface without access", Bad, [](R r) { r.surfaces[1].access = 0; });
    expect(b, "unknown access to a surface", Bad, [](R r) { r.surfaces[1].access = 4 | G57_READS; });
    expect(b, "writing a surface mapped for reading", Not, [](R r) { r.surfaces[1].access = G57_WRITES; });
    expect(b, "reading and writing it", Not, [](R r) { r.surfaces[1].access = G57_READS | G57_WRITES; });
    expect(b, "a surface twice", Ok, [&](R r) { r.surfaces = {{b.shown, G57_READS}, {b.looked, G57_READS}, {b.shown, G57_WRITES}}; },
           [&](S s) { return s.surfaces == 2 && s.surface[0].surface == &b.surface && s.surface[0].access == 3 && s.surface[1].surface == &b.other; });
    expect(b, "a surface by two handles", Ok, [&](R r) { r.surfaces = {{b.shown, G57_READS}, {b.shown2, G57_WRITES}, {b.looked, G57_READS}}; },
           [&](S s) { return s.surfaces == 2 && s.surface[0].access == 3 && s.surface[1].surface == &b.other && s.surface[1].submission == &s &&
                             b.object<Object>(b.shown)->references + b.object<Object>(b.shown2)->references == 3; /* one of the two stays */ });

    /* Ranges */
    const auto range = [&](const char *name, Error want, g57_range g) { expect(b, name, want, [=](R r) { r.ranges[1] = g; }); };
    const uint64_t n = 1u << 20;
    range("the whole memory", Ok, {b.data2, 3, 0, n});
    range("its last byte", Ok, {b.data2, 1, n - 1, 1});
    range("a byte too long", Bad, {b.data2, 1, 0, n + 1});
    range("behind the end", Bad, {b.data2, 1, n, 1});
    range("far behind the end", Bad, {b.data2, 1, n + 5, 1});
    range("nothing", Bad, {b.data2, 1, 0, 0});
    range("around the end of the numbers", Bad, {b.data2, 1, ~0ull, 2});
    range("around with a small offset", Bad, {b.data2, 1, 4096, ~0ull - 4095});
    range("no access", Bad, {b.data2, 0, 0, 1});
    range("unknown access", Bad, {b.data2, 5, 0, 1});
    range("writing tables", Not, {b.tables, G57_WRITES, 0, 1});
    range("writing a surface mapped for reading", Not, {b.looked, 3, 0, 1});
    range("memory that is not cached", Bad, {b.combined, G57_READS, 0, 1});
    /* 256 surfaces in any order, some of them more than once */
    std::vector<Surface> many_surfaces(200);
    std::vector<uint32_t> shown;
    for (Surface &x : many_surfaces) shown.push_back(b.add_surface(&x));
    std::mt19937 random(3);
    for (int round = 0; round < 50; ++round) {
        std::vector<uint32_t> access(200);
        expect(b, "256 surfaces", Ok, [&](R r) {
            r.surfaces.clear(), std::fill(access.begin(), access.end(), 0u);
            for (int i = 0; i < 256; ++i) {
                const uint32_t k = random() % 200u, a = 1u + random() % 3u;
                r.surfaces.push_back({shown[k], a}), access[k] |= a;
            }
        }, [&](S s) {
            uint32_t there = 0;
            for (const uint32_t a : access) there += a != 0u;
            bool ok = s.surfaces == there;
            for (uint32_t i = 0; i < s.surfaces; ++i) {
                const size_t k = size_t(s.surface[i].surface - many_surfaces.data());
                ok &= k < 200 && s.surface[i].access == access[k] && s.surface[i].submission == &s, access[k] = 0;
            }
            return ok;
        });
    }
    b.close();
}

/* Against a map of the bytes: everything asked for is there, with its access, nothing else but what is between, and nothing twice */
static void joining() {
    Bench b;
    std::mt19937 random(1);
    const uint32_t handles[] = {b.data, b.data2, b.shown};
    int joined = 0;
    for (int round = 0; round < 3000; ++round) {
        Request r;
        r.head.queue = b.queue;
        uint8_t map[3][256]{}, got[3][256]{};
        for (uint32_t i = random() % 24u; i--;) {
            const uint32_t m = random() % 3u, at = random() % 256u, n = 1u + random() % (round % 2 ? 16u : 256u), access = 1u + random() % 3u;
            if (at + n > 256u) continue;
            r.ranges.push_back({handles[m], access, at, n});
            for (uint32_t k = at; k < at + n; ++k)
                map[m][k] |= uint8_t(access);
        }
        Submission *s;
        if (read(b, r.bytes(), s) != Error::Ok) die("joining refused");
        joined += s->ranges < r.ranges.size();
        bool ok = s->ranges <= r.ranges.size();
        for (uint32_t i = 0; i < s->ranges; ++i) {
            const CacheRange &c = s->range[i];
            uint32_t m = 0;
            while (b.object<Memory>(handles[m]) != c.memory)
                ++m;
            uint32_t seen = 0;
            for (uint64_t k = c.offset; k < c.offset + c.bytes; ++k) {
                ok &= !got[m][k] && map[m][k];
                got[m][k] = uint8_t(c.access), seen |= map[m][k];
            }
            ok &= seen == c.access;
            for (uint32_t k = 0; k < i; ++k)
                ok &= s->range[k].memory != c.memory || s->range[k].offset + s->range[k].bytes < c.offset;
        }
        for (int m = 0; m < 3; ++m)
            for (int k = 0; k < 256; ++k)
                ok &= (got[m][k] & map[m][k]) == map[m][k];
        drop_submission(b.os, s);
        CHECK(ok && b.balanced());
    }
    CHECK(joined > 1000);
    b.close();
}

static void small_calls() {
    const auto Ok = Error::Ok, Bad = Error::BadArgument, Not = Error::NotAllowed;
    for (uint32_t c = 0; c < G57_CALLS; ++c)
        CHECK(allowed(G57_DRAW, c) == (c == G57_COUNTERS ? Not : Ok) && allowed(G57_DISPLAY, c) == allowed(G57_DRAW, c) &&
              allowed(G57_MEASURE, c) == (c == G57_COUNTERS ? Ok : Not));
    CHECK(allowed(G57_DRAW, G57_CALLS) == Bad && allowed(G57_MEASURE, ~0u) == Bad);
    uint32_t n;
    CHECK(narrow(0xffffffffu, n) && n == 0xffffffffu && !narrow(1ull << 32 | 5, n) && !narrow(~0ull, n));

    const uint64_t page = G57_PAGE, low = G57_LOWEST, high = G57_HIGHEST, large = 1u << 30;
    CHECK(check_place(low, page) == Ok && check_place(high - page, page) == Ok && check_place(low, high - low) == Ok);
    CHECK(check_place(low - page, page) == Bad && check_place(0, page) == Bad && check_place(high, page) == Bad && check_place(high - page, 2 * page) == Bad);
    CHECK(check_place(low, 0) == Bad && check_place(low + 1, page) == Bad && check_place(low, page + 1) == Bad && check_place(low + 4096, page) == Bad);
    CHECK(check_place(low, 0 - page) == Bad && check_place(0 - page, page) == Bad && check_place(0 - page, 2 * page) == Bad);

    CHECK(check_memory({low, page, G57_DATA, G57_NO_CPU}, large) == Ok && check_memory({low, large, G57_CODE, G57_WRITE_COMBINED}, large) == Ok);
    CHECK(check_memory({low, large + page, G57_DATA, G57_CACHED}, large) == Error::NoResources && check_memory({low, 0, 0, 0}, large) == Bad);
    CHECK(check_memory({low, page, 3, 0}, large) == Bad && check_memory({low, page, 0, 3}, large) == Bad && check_memory({1, page, 0, 0}, large) == Bad);

    CHECK(check_surface_memory({low, 7, 0}) == Ok && check_surface_memory({low, 7, 1}) == Ok && check_surface_memory({low, 0, 1}) == Bad);
    CHECK(check_surface_memory({low, 7, 2}) == Bad && check_surface_memory({low + 1, 7, 0}) == Bad && check_surface_memory({high, 7, 0}) == Bad);

    const uint64_t piece = 2u << 20;
    CHECK(check_heap({low, piece}) == Ok && check_heap({low, (1ull << 32) - piece}) == Ok && check_heap({low, 1ull << 32}) == Bad);
    CHECK(check_heap({low + page, piece}) == Bad && check_heap({low, piece + page}) == Bad && check_heap({low, 0}) == Bad);
    CHECK(check_heap({high - piece, 2 * piece}) == Bad && check_heap({0, piece}) == Bad && check_heap({low, 1ull << 40}) == Bad);

    const uint64_t cpu = 7ull << 40;
    CHECK(check_import({low, cpu, page, 0, 0}, large) == Ok && check_import({low, cpu, large, 1, 0}, large) == Ok && check_import({low, cpu, large + page, 1, 0}, large) == Error::NoResources);
    CHECK(check_import({low, cpu, page, 2, 0}, large) == Bad && check_import({low, cpu, page, 1, 1}, large) == Bad && check_import({low, 0, page, 1, 0}, large) == Bad);
    CHECK(check_import({low, cpu + 4096, page, 1, 0}, large) == Bad && check_import({low, cpu, page + 1, 1, 0}, large) == Bad && check_import({low, cpu, 0, 1, 0}, large) == Bad);
    CHECK(check_import({low + 1, cpu, page, 1, 0}, large) == Bad && check_import({low, 0 - page, 2 * page, 1, 0}, large) == Bad && check_import({0, cpu, page, 1, 0}, large) == Bad);

    CHECK(check_queue(G57_DRAW, G57_NORMAL) == Ok && check_queue(G57_DRAW, G57_BACKGROUND) == Ok && check_queue(G57_DISPLAY, G57_HIGHEST_PRIORITY) == Ok);
    CHECK(check_queue(G57_DRAW, G57_HIGHEST_PRIORITY) == Not && check_queue(G57_DISPLAY, 3) == Bad && check_queue(G57_DISPLAY, 1ull << 32) == Bad);

    Memory m{};
    Surface s{};
    CHECK(check_purge(m, G57_PURGE_ASK) == Ok && check_purge(m, G57_PURGE_EMPTY) == Ok && check_purge(m, 4) == Bad && check_purge(m, 1ull << 32) == Bad);
    m.surface = &s;
    CHECK(check_purge(m, G57_PURGE_ASK) == Ok && check_purge(m, G57_PURGE_VOLATILE) == Not);
    m.surface = nullptr, m.imported = true;
    CHECK(check_purge(m, G57_PURGE_ASK) == Ok && check_purge(m, G57_PURGE_KEEP) == Not && check_purge(m, G57_PURGE_EMPTY) == Not);
}

static void waiting() {
    Bench b;
    Point out[G57_WAIT_POINTS];
    const auto ask = [&](const g57_wait &w) { return read_wait(b.os, b.handles, b.lock, w, out); };
    g57_wait w{};
    w.points = 3, w.all = 1;
    w.point[0] = {b.timeline, 0, 9}, w.point[1] = {b.queue, 0, 2}, w.point[2] = {b.timeline, 0, 1};
    CHECK(ask(w) == Error::Ok && out[0].timeline == b.object<Timeline>(b.timeline) && out[0].value == 9);
    CHECK(out[1].timeline->object.kind == Kind::Queue && out[1].value == 2 && out[0].timeline->object.references == 3);
    drop_points(b.os, out, 3);
    CHECK(b.balanced());
    for (const uint32_t h : {b.heap, b.data, 0u, b.queue + (1u << 16)}) {
        w.point[2].timeline = h;
        CHECK(ask(w) == Error::NoHandle && b.balanced());
    }
    w.point[2] = {b.queue, G57_ADMITTED, 1};
    CHECK(ask(w) == Error::Ok && out[2].admitted && !out[1].admitted && out[2].timeline == out[1].timeline);
    drop_points(b.os, out, 3);
    CHECK(b.balanced());
    w.point[2] = {b.timeline, G57_ADMITTED, 1}; /* only a queue has that */
    CHECK(ask(w) == Error::NoHandle && b.balanced());
    w.point[2] = {b.queue, 2, 1};
    CHECK(ask(w) == Error::BadArgument && b.balanced());
    w.point[2].kind = 0;
    w.all = 2;
    CHECK(ask(w) == Error::BadArgument && b.balanced());
    w.all = 0;
    for (const uint32_t n : {0u, 65u, 0xffffffffu}) {
        w.points = n;
        CHECK(ask(w) == Error::BadArgument && b.balanced());
    }
    for (auto &p : w.point)
        p = {b.queue, 0, 1};
    w.points = 64;
    CHECK(ask(w) == Error::Ok);
    drop_points(b.os, out, 64);
    CHECK(b.balanced());
    b.close();
}

static void handles() {
    TestOs os;
    std::mutex lock;
    Handles t{};
    std::vector<Timeline *> objects;
    std::vector<uint32_t> numbers;
    const auto add = [&](uint32_t &h) {
        Timeline *const o = make<Timeline>(Kind::Timeline);
        const Error e = add_handle(os, lock, t, o->object, h);
        if (e == Error::Ok)
            objects.push_back(o), numbers.push_back(h);
        else
            delete o;
        return e;
    };
    uint32_t h = 0;
    CHECK(!t.take(0, Kind::Timeline) && !t.remove(0) && !t.remove(1u << 16)); /* still without a table */
    /* Each growth fails once, and nothing changes */
    for (uint32_t n = 0; n < 65536u; ++n) {
        if (n == 0 || (n >= 64 && !(n & (n - 1)))) {
            os.fail_at = 0;
            CHECK(add(h) == Error::NoMemory && t.count() == n);
        }
        if (add(h) != Error::Ok) die("the table does not grow");
    }
    CHECK(os.blocks == 1 && os.bytes == 65536 * 16);
    CHECK(add(h) == Error::NoResources && t.count() == 65536u);
    CHECK(std::set<uint32_t>(numbers.begin(), numbers.end()).size() == 65536u && *std::min_element(numbers.begin(), numbers.end()) >= 1u << 16);
    bool ok = true;
    for (size_t i = 0; i < numbers.size(); ++i) {
        Object *const o = t.take(numbers[i], Kind::Timeline);
        ok &= o == &objects[i]->object && o->references == 2u && !t.take(numbers[i], Kind::Queue) && !t.take(numbers[i] + (1u << 16), Kind::Timeline);
        if (o) release(os, *o);
    }
    CHECK(ok);
    /* The old number never leads to what is in its place now */
    const uint32_t old = numbers[777];
    Object *const o = t.remove(old);
    CHECK(o == &objects[777]->object && o->references == 1u && !t.remove(old) && !t.take(old, Kind::Timeline));
    release(os, *o);
    CHECK(add(h) == Error::Ok && (h & 0xffffu) == (old & 0xffffu) && h != old && !t.take(old, Kind::Timeline) && !t.remove(old));
    /* Closing */
    CHECK(!t.any() && t.count() == 65536u);
    t.close();
    CHECK(!t.take(numbers[0], Kind::Timeline) && t.remove(numbers[0]) == &objects[0]->object && !t.remove(numbers[0]));
    release(os, objects[0]->object);
    uint32_t n = 1;
    while (Object *const gone = t.any()) {
        release(os, *gone), ++n;
    }
    CHECK(n == 65536u && !t.count() && !t.any());
    CHECK(add(h) == Error::Closed);
    free_handles(os, t);
    free_handles(os, t);
    CHECK(!os.blocks && !os.bytes);

    /* No number comes twice, also when the generations of a place are used up */
    Handles u{};
    Timeline *const one = make<Timeline>(Kind::Timeline);
    std::vector<bool> seen(1ull << 32);
    ok = true;
    uint32_t last = 0;
    for (uint32_t i = 0; i < 200'000u; ++i) {
        ok &= add_handle(os, lock, u, one->object, h) == Error::Ok && !seen[h] && h >> 16;
        seen[h] = true;
        last = std::max(last, h & 0xffffu);
        ok &= u.remove(h) == &one->object && !u.take(h, Kind::Timeline);
    }
    CHECK(ok && last == 3u);
    /* Two threads bring memory at the same time: the slower one has its own back */
    Handles v{};
    void *const a = os.allocate(v.wants()), *const c = os.allocate(v.wants());
    const uint64_t bytes = v.wants();
    CHECK(!v.grow({a, bytes}).memory);
    CHECK(v.grow({c, bytes}).memory == c);
    os.release(c, bytes);
    u.close(), v.close();
    CHECK(!u.any() && !v.any());
    free_handles(os, u), free_handles(os, v);
    release(os, one->object);
    CHECK(!os.blocks && !os.bytes);
}

#endif

/* Programs' threads that add, free, submit and wait with each other's handles, and one that closes in the middle. For ThreadSanitizer */
static void threads(double seconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    uint64_t rounds = 0;
    std::atomic<uint64_t> accepted{}, refused{}, waited{};
    while (std::chrono::steady_clock::now() < end) {
        TestOs os;
        std::mutex lock;
        Handles table{};
        Connection connection{};
        Surface surface{};
        std::atomic<uint32_t> shared[32]{};
        std::atomic<bool> go{true};
        std::atomic<int64_t> made{};
        const auto work = [&](uint32_t seed) {
            std::mt19937 random(seed);
            for (int i = 0; go || i < 200; ++i) {
                const auto pick = [&](uint32_t kind) { return shared[kind * 8u + random() % 8u].load(); };
                const uint32_t kind = random() % 4u, what = random() % 8u;
                if (what < 2u) {
                    Object *o;
                    if (kind == 0u) o = &make<Queue>(Kind::Queue)->object;
                    else if (kind == 1u) o = &make<Heap>(Kind::Heap)->object;
                    else if (kind == 2u) o = &make<Timeline>(Kind::Timeline)->object;
                    else {
                        Memory *const m = make<Memory>(Kind::Memory);
                        m->range.bytes = 4096, m->cpu = G57_CACHED, m->gpu_writes = true, m->surface = &surface;
                        o = &m->object;
                    }
                    ++made;
                    uint32_t h;
                    if (add_handle(os, lock, table, *o, h) == Error::Ok)
                        shared[kind * 8u + random() % 8u] = h;
                    else
                        release(os, *o);
                } else if (what == 2u) {
                    os.lock(lock);
                    Object *const o = table.remove(pick(kind));
                    os.unlock(lock);
                    if (o) release(os, *o);
                } else if (what == 3u) {
                    g57_wait w{};
                    w.points = 2, w.point[0].timeline = pick(0u), w.point[1].timeline = pick(2u);
                    Point p[G57_WAIT_POINTS];
                    if (read_wait(os, table, lock, w, p) == Error::Ok) drop_points(os, p, 2u), ++waited;
                } else {
                    Request r;
                    r.head.queue = pick(0u);
                    r.items = {{G57_PASS, 0, pick(1u), 0, kChain, kChain, 0}};
                    r.waits = {{pick(2u), 0, 1}};
                    r.surfaces = {{pick(3u), 1}, {pick(3u), 2}};
                    r.ranges = {{pick(3u), 1, 0, 100}, {pick(3u), 2, 50, 100}};
                    const auto bytes = r.bytes();
                    Submission *s;
                    if (read_submission(os, table, lock, connection, bytes.data(), bytes.size(), s) == Error::Ok)
                        drop_submission(os, s), ++accepted;
                    else
                        ++refused;
                }
            }
        };
        std::vector<std::thread> all;
        for (uint32_t n = 0; n < 4u; ++n)
            all.emplace_back(work, uint32_t(rounds * 4u + n));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        os.lock(lock), table.close(), os.unlock(lock);
        for (;;) {
            os.lock(lock);
            Object *const o = table.any();
            os.unlock(lock);
            if (!o) break;
            release(os, *o);
        }
        go = false;
        for (auto &t : all)
            t.join();
        if (table.count()) die("something was added after closing");
        free_handles(os, table);
        if (os.blocks || os.bytes || os.destroyed != made) die("something is left behind, or went twice");
        ++rounds;
    }
    printf("threads: %llu rounds, %llu submissions accepted, %llu refused, %llu waits\n", (unsigned long long)rounds, (unsigned long long)accepted.load(),
           (unsigned long long)refused.load(), (unsigned long long)waited.load());
    CHECK(accepted > 100u && refused > 100u && waited > 100u);
}

/* Creating beside closing, at the moment when it matters: whoever gets a handle is seen by the closer, the others keep their object */
static void late(double seconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    uint64_t rounds = 0, in = 0, out = 0;
    for (; std::chrono::steady_clock::now() < end; ++rounds) {
        TestOs os;
        std::mutex lock;
        Handles table{};
        std::atomic<int> ready{};
        std::atomic<uint32_t> entered{}, refused{};
        const auto create = [&] {
            for (++ready; ready < 3;) {}
            for (int i = 0; i < 100; ++i) { /* past the first growth */
                Timeline *const t = make<Timeline>(Kind::Timeline);
                uint32_t h;
                const Error e = add_handle(os, lock, table, t->object, h);
                if (e == Error::Ok) ++entered;
                else if (e == Error::Closed) ++refused, release(os, t->object);
                else die("neither entered nor closed");
            }
        };
        std::thread a(create), b(create);
        for (++ready; ready < 3;) {}
        for (volatile uint32_t spin = uint32_t(rounds * 37u % 20000u); spin; spin = spin - 1u) {}
        os.lock(lock), table.close(), os.unlock(lock);
        uint32_t seen = 0;
        for (;; ++seen) {
            os.lock(lock);
            Object *const o = table.any();
            os.unlock(lock);
            if (!o) break;
            release(os, *o);
        }
        a.join(), b.join();
        if (seen != entered || table.count() || os.destroyed != 200) die("an object with a handle that the closer did not see");
        free_handles(os, table);
        if (os.blocks || os.bytes) die("memory left behind");
        in += entered, out += refused;
    }
    printf("creating beside closing: %llu rounds, %llu entered, %llu refused\n", (unsigned long long)rounds, (unsigned long long)in, (unsigned long long)out);
    CHECK(in && out);
}

int main(int n, char **args) {
    const bool quick = n > 1 && !strcmp(args[1], "short");
#ifdef THREADS
    const double seconds = quick ? 2 : 20;
#else
    const double seconds = quick ? 0.5 : 4;
    requests(), joining(), small_calls(), waiting(), handles();
#endif
    threads(seconds), late(seconds / 2);
    printf("calls_test: %d checks, %d wrong\n", checks, wrong);
    return wrong != 0;
}
