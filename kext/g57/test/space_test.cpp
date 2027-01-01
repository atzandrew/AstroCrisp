// SPDX-License-Identifier: MIT
/* Tests g57_space.hpp and g57_tables.hpp on the computer: against a simple reference and a GPU that keeps everything it has read until it is told to forget,
 * and then with g57_hw.hpp on the GPU of model.hpp.
 *
 *   space_test              cases, seeds 1 to 200, the model with 300 seeds. `short`: fewer seeds
 *   space_test random A B   seeds A to B - 1. A failure says the seed
 *   space_test speed        how long it takes
 * With THREADS, for ThreadSanitizer: 30 s (`short`: 4) of four programs' threads, a GPU thread and a finisher. */
#include "../g57_space.hpp"
#include "test_os.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sys/mman.h>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace astro::g57;

static uint64_t g_seed, g_checks;
static const char *g_case = "";
[[noreturn]] static void fail(const char *what, int line) {
    fprintf(stderr, "FAILED: %s (line %d, seed %llu) %s\n", what, line, (unsigned long long)g_seed, g_case);
    _Exit(1);
}
#define CHECK(x) ((x) ? void(0) : fail(#x, __LINE__))

static constexpr uint64_t K16 = 16384u, MB = 1u << 20, GB = 1u << 30;

struct Random {
    uint64_t s;
    uint64_t next() {
        uint64_t z = s += 0x9e3779b97f4a7c15u;
        z = (z ^ z >> 30) * 0xbf58476d1ce4e5b9u, z = (z ^ z >> 27) * 0x94d049bb133111ebu;
        return z ^ z >> 31;
    }
    uint64_t below(uint64_t n) { return next() % n; }
    bool one_in(uint64_t n) { return !below(n); }
};

/* ---- The outside. Table pages come out of one area and hold rubbish at first; each goes back once, unchanged. Simpler than the one of test_os.hpp, so that
 * many steps are possible, somebody else can get in at a chosen gap, and ThreadSanitizer sees the walks of the GPU too ---- */

static thread_local int t_locks;
struct OwnOs {
    static constexpr uint64_t kBase = 0x1'0000'0000u, kPages = 16384u;
    struct Lock {
        std::mutex m;
    };
    uint8_t *area = static_cast<uint8_t *>(mmap(nullptr, kPages * K16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
    std::mutex m;
    std::vector<bool> used = std::vector<bool>(kPages);
    uint64_t from = 0u, pages = 0u, most_pages = 0u;
    std::map<void *, uint64_t> blocks;
    std::atomic<uint64_t> calls{0u}, locked{0u}, wakes{0u};
    std::atomic<uint64_t> fail_at{0u}; /* the allocation with this number fails */
    std::atomic<uint64_t> fail_one_in{0u};
    /* Somebody else who gets in at the n-th time from now that the lock is given away */
    uint64_t gap = 0u;
    std::function<void()> other;
    bool bad_page = false; /* table memory that the GPU can't reach */
    ~OwnOs() { munmap(area, kPages * K16); }

    void lock(Lock &l) { CHECK(!t_locks), l.m.lock(), t_locks = 1, locked.fetch_add(1u, std::memory_order_relaxed); } /* must not seem to put threads in order */
    void unlock(Lock &l) {
        CHECK(t_locks), t_locks = 0, l.m.unlock();
        if (gap && !--gap) std::exchange(other, nullptr)();
    }
    void wake_finisher() { CHECK(!t_locks), ++wakes; }
    bool fails() {
        const uint64_t n = 1u + calls.fetch_add(1u, std::memory_order_relaxed), one_in = fail_one_in;
        return n == fail_at || (one_in && Random{n}.one_in(one_in));
    }
    void *allocate(uint64_t bytes) {
        CHECK(!t_locks);
        if (fails()) return nullptr;
        void *const p = calloc(1u, bytes);
        std::lock_guard g(m);
        blocks[p] = bytes;
        return p;
    }
    void release(void *p, uint64_t bytes) {
        CHECK(!t_locks);
        std::lock_guard g(m);
        const auto at = blocks.find(p);
        CHECK(at != blocks.end() && at->second == bytes);
        blocks.erase(at);
        free(p);
    }
    bool table_page(TablePage &p) {
        CHECK(!t_locks);
        if (fails()) return false;
        std::lock_guard g(m);
        while (used[from % kPages])
            ++from;
        const uint64_t n = from++ % kPages;
        used[n] = true, ++pages, most_pages = std::max(most_pages, pages);
        p.cpu = reinterpret_cast<volatile uint64_t *>(area + n * K16), p.pa = bad_page ? 1ull << 40 : kBase + n * K16;
        p.backing = reinterpret_cast<void *>(n * 8u + 1u);
        fill(n);
        return true;
    }
    void fill(uint64_t n) { /* an entry that looks good and leads to where nothing is */
        for (uint64_t i = 0u; i < K16 / 8u; ++i)
            __atomic_store_n(reinterpret_cast<uint64_t *>(area + n * K16) + i, 0xbad'bad0'0003u, __ATOMIC_RELAXED);
    }
    void release_table_page(const TablePage &p) {
        CHECK(!t_locks);
        std::lock_guard g(m);
        const uint64_t n = uint64_t(reinterpret_cast<const volatile uint8_t *>(p.cpu) - area) / K16;
        CHECK(n < kPages && used[n] && p.backing == reinterpret_cast<void *>(n * 8u + 1u) && (bad_page || p.pa == kBase + n * K16));
        used[n] = false, --pages;
        fill(n);
    }
    uint64_t read(uint64_t pa) const {
        CHECK(pa >= kBase && pa < kBase + kPages * K16 && !(pa & 7u));
        return __atomic_load_n(reinterpret_cast<uint64_t *>(area + (pa - kBase)), __ATOMIC_RELAXED);
    }
};
using TestSpace = Space<OwnOs>;

/* ---- The GPU: reads the tables as Arm describes them, and believes what it has read, also that there was nothing, until it has to forget it ---- */

static constexpr uint64_t kData = 3u | 1u << 6 | 3u << 8 | 1u << 10 | 1ull << 54, kReadOnly = kData | 1u << 7, kCode = kReadOnly & ~(1ull << 54);
static uint64_t flags_of(Access a) { return a == Access::Write ? kData : a == Access::Read ? kReadOnly : kCode; }
struct Gpu {
    const OwnOs &os;
    uint64_t root;
    std::unordered_map<uint64_t, uint64_t> known; /* level and the address in units of that level: the entry */
    /* The last entry for an address, 0: a fault */
    uint64_t walk(uint64_t va, bool keep = true) {
        uint64_t table = root;
        for (uint32_t shift = 39u;; shift -= 9u) {
            const uint64_t key = uint64_t{shift} << 48 | va >> shift;
            const auto at = keep ? known.find(key) : known.end();
            const uint64_t entry = at != known.end() ? at->second : os.read(table + (va >> shift & 511u) * 8u);
            if (keep) known[key] = entry;
            if (!entry || shift == 12u) return entry;
            CHECK((entry & 0xffff'0000'0000'0fffu) == 3u);
            table = entry & 0xffff'ffff'f000u;
        }
    }
    void forget(uint64_t first, uint64_t last) {
        for (auto i = known.begin(); i != known.end();) {
            const uint32_t shift = uint32_t(i->first >> 48);
            const uint64_t from = (i->first & 0xffff'ffff'ffffu) << shift, to = from + (1ull << shift) - 1u;
            i = from <= last && to >= first ? known.erase(i) : std::next(i);
        }
    }
};

/* ---- Random operations beside a reference ---- */

enum class Is { Living, Retiring, Out };
struct Thing {
    Range range{};
    uint64_t first, bytes;
    bool heap, seen = false;
    Access access;
    Is is = Is::Living;
    uint64_t after = 0u;
    std::map<uint64_t, uint64_t> page; /* offset: physical address */
};

struct World {
    Random random;
    OwnOs os;
    std::unique_ptr<TestSpace> space = std::make_unique<TestSpace>();
    std::unique_ptr<Gpu> gpu;
    std::map<uint64_t, std::unique_ptr<Thing>> things; /* all whose addresses are taken, by address */
    std::vector<uint64_t> free_pages;                  /* the last one back is the first to go out again, so mistakes show */
    uint64_t next_page = 0x2'4000'0000u - K16, accepted = 0u, done = 0u;
    Range *out = nullptr;
    uint64_t out_first = 0u, out_last = 0u;
    bool flushed = false;

    explicit World(uint64_t seed) : random{seed} {
        CHECK(space->init(os, 40u));
        gpu = std::make_unique<Gpu>(Gpu{os, space->root(), {}});
    }
    uint64_t page() {
        if (free_pages.empty()) return next_page -= K16;
        const uint64_t p = free_pages.back();
        free_pages.pop_back();
        return p;
    }
    Thing *at(uint64_t va) {
        auto i = things.upper_bound(va);
        if (i == things.begin()) return nullptr;
        Thing *const t = std::prev(i)->second.get();
        return va < t->first + t->bytes ? t : nullptr;
    }
    Thing *any() {
        if (things.empty()) return nullptr;
        auto i = things.lower_bound(random.below(G57_HIGHEST));
        if (random.one_in(2u) || i == things.end()) i = std::next(things.begin(), long(random.below(things.size())));
        return i->second.get();
    }
    Error expected(uint64_t first, uint64_t bytes, bool heap) {
        const uint64_t unit = heap ? 2u * MB : K16;
        if (!bytes || first % unit || bytes % unit || (heap && bytes >= 4u * GB) || first < G57_LOWEST || first >= G57_HIGHEST || bytes > G57_HIGHEST - first)
            return Error::BadArgument;
        for (auto &[a, t] : things)
            if (a < first + bytes && first < a + t->bytes) return t->is == Is::Living ? Error::BadArgument : Error::Busy;
        return Error::Ok;
    }
    /* Places near the borders of tables of every level, and the ends of the range */
    uint64_t address() {
        static constexpr uint64_t near[] = {G57_LOWEST, 64u * MB, GB, 4u * GB, 512u * GB, 1024u * GB, 64u * 1024u * GB, G57_HIGHEST};
        const uint64_t unit = random.one_in(3u) ? 2u * MB : K16;
        return near[random.below(8u)] + (random.below(600u) - 300u) * unit;
    }
    uint64_t size() {
        switch (random.below(8u)) {
        case 0: return (1u + random.below(600u)) * K16;
        case 1: return 128u * K16;
        case 2: return (1u + random.below(40u)) * 2u * MB;
        default: return (1u + random.below(6u)) * K16;
        }
    }

    Error enter(Thing &t, uint64_t offset, uint32_t count, uint64_t fail_at = 0u) {
        std::vector<uint64_t> p(count);
        for (auto &x : p)
            x = page();
        const uint64_t pages = os.pages, blocks = os.blocks.size();
        os.fail_at = fail_at ? os.calls + fail_at : 0u;
        const Error e = space->enter(t.range, offset, p.data(), count, t.access);
        os.fail_at = 0u;
        if (e == Error::Ok) {
            t.seen = true;
            for (uint32_t i = 0u; i < count; ++i)
                t.page[offset + i * K16] = p[i];
        } else {
            CHECK(os.pages == pages && os.blocks.size() == blocks);
            free_pages.insert(free_pages.end(), p.rbegin(), p.rend());
        }
        return e;
    }
    Thing *create(uint64_t first, uint64_t bytes, bool heap) {
        auto t = std::make_unique<Thing>();
        t->first = first, t->bytes = bytes, t->heap = heap, t->access = heap ? Access::Write : Access(random.below(3u));
        const Error want = expected(first, bytes, heap);
        CHECK(space->reserve(t->range, first, bytes, heap) == want);
        if (want != Error::Ok) return nullptr;
        return (things[first] = std::move(t)).get();
    }
    void give_back(Thing &t) {
        for (auto &[offset, pa] : t.page)
            free_pages.push_back(pa);
        things.erase(t.first);
    }
    void drop(Thing &t) { /* before it has a handle */
        const bool gone = space->cancel(t.range);
        CHECK(gone == !t.seen);
        if (gone) give_back(t);
        else t.is = Is::Retiring, t.after = 0u;
    }
    void retire(Thing &t) {
        space->retire(t.range, accepted);
        t.is = Is::Retiring, t.after = accepted;
    }
    bool take_out() {
        if (!space->due(done, out_first, out_last, out)) {
            CHECK(!out);
            return false;
        }
        uint32_t n = 0u;
        uint64_t a = ~0ull, b = 0u;
        for (Range *r = out; r; r = r->next, ++n) {
            Thing *const t = at(r->first);
            CHECK(t && &t->range == r && t->is == Is::Retiring && t->after <= done);
            t->is = Is::Out;
            a = std::min(a, t->first), b = std::max(b, t->first + t->bytes - 1u);
            for (auto &[offset, pa] : t->page) /* nothing leads there any more but what the GPU remembers */
                CHECK(!gpu->walk(t->first + offset, false));
        }
        CHECK(n <= 256u && out_first <= a && out_last >= b);
        flushed = false;
        return true;
    }
    void finish() {
        if (!flushed) {
            gpu->forget(out_first, out_last);
            flushed = true;
            return;
        }
        space->forgotten(out);
        std::vector<Thing *> gone;
        for (Range *r = out; r; r = r->next)
            gone.push_back(at(r->first));
        out = nullptr;
        for (Thing *t : gone)
            give_back(*t);
    }
    void look(uint64_t va, bool must) {
        const uint64_t entry = gpu->walk(va);
        Thing *const t = at(va);
        const auto p = t ? t->page.find((va - t->first) & ~(K16 - 1u)) : std::map<uint64_t, uint64_t>::iterator{};
        const bool there = t && p != t->page.end();
        ++g_checks;
        if (entry) CHECK(there && entry == (((p->second + (va & (K16 - 1u))) & ~4095ull) | flags_of(t->access)));
        else CHECK(!there || t->is == Is::Out || !must);
    }
    void chain() { /* begins: the GPU is told what is new, and then all has to be right */
        uint64_t first, last;
        if (space->added(first, last)) gpu->forget(first, last);
        CHECK(!space->added(first, last));
        for (int i = 0; i < 30; ++i)
            if (Thing *const t = any()) {
                look(t->first + random.below(t->bytes), true);
                if (!t->page.empty()) look(t->first + std::next(t->page.begin(), long(random.below(t->page.size())))->first + random.below(K16), true);
                look(t->first - 1u - random.below(40u) * K16, true), look(t->first + t->bytes + random.below(40u) * K16, true);
            }
    }
    void heap_at(uint64_t va) {
        Range *r = nullptr;
        uint32_t piece = 0u;
        bool there = false;
        Thing *const t = at(va);
        const bool want = t && t->heap && t->is != Is::Out;
        CHECK(space->heap_at(va, r, piece, there) == want);
        if (want) CHECK(r == &t->range && piece == (va - t->first) / (2u * MB) && there == (t->page.count(piece * 2u * MB) != 0u));
    }
    /* The tree by its public links: order, parents, heights */
    uint32_t tree(const Range *r, uint64_t from, uint64_t to, size_t &count) {
        if (!r) return 0u;
        CHECK(r->first >= from && r->first + r->bytes <= to);
        ++count;
        for (const Range *c : r->child)
            CHECK(!c || c->parent == r);
        const uint32_t a = tree(r->child[0], from, r->first, count), b = tree(r->child[1], r->first + r->bytes, to, count);
        CHECK(a <= b + 1u && b <= a + 1u);
        return std::max(a, b) + 1u;
    }
    void check_all() {
        if (!things.empty()) {
            const Range *top = &things.begin()->second->range;
            while (top->parent)
                top = top->parent;
            size_t count = 0u;
            tree(top, 0u, G57_HIGHEST, count);
            CHECK(count == things.size());
        }
        for (auto &[a, t] : things)
            for (auto &[offset, pa] : t->page)
                CHECK(gpu->walk(a + offset, false) == (t->is == Is::Out ? 0u : pa | flags_of(t->access)));
    }
    void step() {
        switch (random.below(16u)) {
        case 0: case 1: case 2: case 3: {
            const uint64_t a = address(), n = size();
            Thing *const t = create(a, n, false);
            if (!t) break;
            const uint32_t pages = uint32_t(n / K16), part = random.one_in(4u) ? uint32_t(1u + random.below(pages)) : pages;
            const Error e = enter(*t, 0u, part, random.one_in(4u) ? 1u + random.below(4u) : 0u);
            CHECK(e == Error::Ok || e == Error::NoMemory);
            if (e != Error::Ok || random.one_in(12u)) drop(*t);
            else if (part < pages) CHECK(enter(*t, part * K16, pages - part) == Error::Ok);
            break;
        }
        case 4: (void)create(address() & ~(2u * MB - 1u), (1u + random.below(64u)) * 2u * MB, true); break;
        case 5: case 6: case 7:
            for (int i = 0; i < 20; ++i)
                if (Thing *const t = any(); t && t->heap) {
                    const uint64_t offset = random.below(t->bytes / (2u * MB)) * 2u * MB;
                    const bool again = t->page.count(offset);
                    const Error e = enter(*t, offset, 128u, random.one_in(6u) ? 1u : 0u);
                    CHECK(e == (t->is == Is::Out ? Error::Closed : again ? Error::BadArgument : e == Error::NoMemory ? e : Error::Ok));
                    break;
                }
            break;
        case 8: case 9:
            if (Thing *const t = any(); t && t->is == Is::Living) retire(*t);
            break;
        case 10:
            for (int i = 0; i < 10; ++i)
                if (Thing *const t = any(); t && t->is != Is::Living) {
                    CHECK(space->keep(t->range) == (t->is == Is::Retiring));
                    if (t->is == Is::Retiring) t->is = Is::Living;
                    break;
                }
            break;
        case 11: accepted += random.below(3u), done += random.below(accepted - done + 1u); break;
        case 12: case 13:
            if (out) finish();
            else (void)take_out();
            break;
        case 14: chain(); break;
        case 15:
            if (Thing *const t = any()) heap_at(t->first + random.below(t->bytes)), heap_at(t->first - 1u), heap_at(t->first + t->bytes);
            /* What the GPU reaches for by itself, at any time. It may not know of new pages yet */
            for (int i = 0; i < 8; ++i)
                if (Thing *const t = any()) look(t->first + random.below(t->bytes), false);
            break;
        }
    }
    void drain() {
        for (auto &[a, t] : things)
            if (t->is == Is::Living) retire(*t);
        done = accepted;
        while (out || take_out())
            finish();
        CHECK(things.empty());
        for (uint64_t i = 0u; i < 512u; ++i)
            CHECK(!os.read(space->root() + i * 8u));
    }
    void close() {
        space->destroy();
        CHECK(!os.pages && os.blocks.empty());
    }
};

[[maybe_unused]] static void random_run(uint64_t seed, int steps) {
    g_seed = seed;
    World w(seed);
    for (int i = 0; i < steps; ++i) {
        w.step();
        if (i % 64 == 0) w.check_all();
    }
    w.check_all();
    if (seed % 4u) w.drain();
    w.close(); /* also with ranges left */
}

/* ---- Cases ---- */

static uint32_t g_cases;
#define CASE(name) g_case = name, ++g_cases;

[[maybe_unused]] static void cases() {
    CASE("no memory for the first table page, or memory that the GPU can't reach") {
        for (uint64_t n = 1u; n <= 2u; ++n) {
            OwnOs os;
            TestSpace s;
            os.fail_at = n;
            CHECK(!s.init(os, 40u) && !os.pages && os.blocks.empty() && !s.root());
            s.destroy();
        }
        OwnOs os;
        TestSpace s;
        os.bad_page = true;
        CHECK(!s.init(os, 40u) && !os.pages && os.blocks.empty());
        os.bad_page = false;
        CHECK(!s.init(os, 31u) && !s.init(os, 49u) && s.init(os, 40u) && s.root());
        s.destroy();
        CHECK(!os.pages && os.blocks.empty());
    }
    CASE("limits of places and sizes") {
        World w(1u);
        struct { uint64_t first, bytes; bool heap, good; } const list[] = {
            {G57_LOWEST, K16, false, true}, {G57_LOWEST - K16, K16, false, false}, {0u, K16, false, false}, {G57_LOWEST - K16, 2u * K16, false, false},
            {G57_HIGHEST - K16, K16, false, true}, {G57_HIGHEST - K16, 2u * K16, false, false}, {G57_HIGHEST, K16, false, false},
            {GB, 0u, false, false}, {GB + 4096u, K16, false, false}, {GB, 4096u, false, false}, {GB, ~0ull - K16 + 1u, false, false}, {~0ull - K16 + 1u, K16, false, false},
            {~0ull - K16 + 1u, 2u * K16, false, false}, {2u * GB, 2u * MB, true, true}, {2u * GB + 4u * MB + K16, 2u * MB, true, false}, {2u * GB + 4u * MB, MB, true, false},
            {8u * GB, 4u * GB, true, false}, {8u * GB, 4u * GB - 2u * MB, true, true}, {G57_HIGHEST - 2u * MB, 4u * MB, true, false}};
        for (auto &l : list) {
            CHECK((w.expected(l.first, l.bytes, l.heap) == Error::Ok) == l.good);
            CHECK((w.create(l.first, l.bytes, l.heap) != nullptr) == l.good);
        }
        Thing &low = *w.at(G57_LOWEST), &high = *w.at(G57_HIGHEST - 1u);
        CHECK(w.enter(low, 0u, 1u) == Error::Ok && w.enter(high, 0u, 1u) == Error::Ok);
        w.chain(), w.check_all();
        w.drain(), w.close();
    }
    CASE("wrong calls of enter") {
        World w(2u);
        Thing &t = *w.create(GB, 4u * K16, false), &h = *w.create(2u * GB, 4u * MB, true);
        const uint64_t good[3] = {K16, 2u * K16, 3u * K16}, odd[1] = {K16 + 4096u}, none[1] = {0u}, far[1] = {1ull << 40};
        auto refuse = [&](Thing &x, uint64_t offset, const uint64_t *p, uint32_t n, Access a) {
            CHECK(w.space->enter(x.range, offset, p, n, a) == Error::BadArgument);
        };
        refuse(t, 0u, good, 0u, Access::Write), refuse(t, 4096u, good, 1u, Access::Write), refuse(t, 2u * K16, good, 3u, Access::Write);
        refuse(t, ~0ull - K16 + 1u, good, 1u, Access::Write), refuse(t, 4u * K16, good, 1u, Access::Write);
        refuse(t, 0u, odd, 1u, Access::Write), refuse(t, 0u, none, 1u, Access::Write), refuse(t, 0u, far, 1u, Access::Write);
        std::vector<uint64_t> piece(128u, K16);
        refuse(h, 0u, piece.data(), 127u, Access::Write), refuse(h, K16, piece.data(), 128u, Access::Write);
        refuse(h, 0u, piece.data(), 128u, Access::Read), refuse(h, 4u * MB, piece.data(), 128u, Access::Write);
        CHECK(w.enter(t, K16, 2u) == Error::Ok);
        for (uint64_t i = 0u; i < 2u; ++i)
            refuse(t, i * K16, good, 2u, Access::Write); /* some are there already */
        CHECK(w.enter(t, 0u, 1u) == Error::Ok && w.enter(t, 3u * K16, 1u) == Error::Ok);
        w.chain(), w.check_all(), w.drain(), w.close();
    }
    CASE("each allocation fails once; the same call works after it") {
        uint32_t failures = 0u;
        for (const uint64_t pages : {1u, 129u, 2100u}) /* the last one goes over a border of 512 GB, and needs more than one page of tables */
            for (uint64_t n = 1u;; ++n) {
                World w(3u);
                Thing &t = *w.create(512u * GB - K16, pages * K16, false);
                const Error e = w.enter(t, 0u, uint32_t(pages), n);
                if (e == Error::Ok) {
                    CHECK(n > 2u);
                    w.drain(), w.close();
                    break;
                }
                ++failures;
                CHECK(e == Error::NoMemory);
                for (uint64_t i = 0u; i < 512u; ++i)
                    CHECK(!w.os.read(w.space->root() + i * 8u));
                if (n % 2u) CHECK(w.enter(t, 0u, uint32_t(pages)) == Error::Ok), w.chain(), w.check_all();
                w.drop(t);
                w.drain(), w.close();
            }
        CHECK(failures >= 15u);
    }
    CASE("one with pages can't be cancelled without the GPU") {
        World w(4u);
        Thing &t = *w.create(GB, K16, false);
        CHECK(w.enter(t, 0u, 1u) == Error::Ok);
        w.accepted = 5u;
        w.chain(), w.look(GB, true);
        w.drop(t);
        CHECK(w.expected(GB, K16, false) == Error::Busy && !w.create(GB, K16, false));
        CHECK(w.take_out()); /* at once, whatever still runs */
        w.look(GB, false);   /* the GPU remembers, and the page is not anybody else's yet */
        CHECK(!w.create(GB, K16, false) && w.enter(t, 0u, 1u) == Error::Closed);
        w.finish(), w.finish();
        CHECK(w.create(GB, K16, false));
        w.drain(), w.close();
    }
    CASE("kept, freed again, cancelled, and the same Range used again") {
        World w(5u);
        Thing &t = *w.create(GB, 4u * K16, false), &u = *w.create(GB + 64u * K16, K16, false);
        CHECK(w.enter(t, 0u, 4u) == Error::Ok);
        CHECK(!w.space->keep(t.range)); /* not freed at all */
        w.accepted = 3u, w.done = 3u;
        w.retire(t);
        CHECK(w.space->keep(t.range));
        t.is = Is::Living;
        w.chain(), w.check_all();
        CHECK(!w.take_out() && !w.create(GB, K16, false)); /* living: BadArgument, as expected() says */
        w.retire(t);
        CHECK(w.space->keep(t.range));
        t.is = Is::Living;
        w.accepted = 7u;
        w.retire(t); /* still in the list from the time before. Now it waits for 7 */
        CHECK(!w.take_out());
        w.done = 7u;
        /* One without pages that was freed and kept is still in the list, so it can't go at once */
        w.retire(u);
        CHECK(w.space->keep(u.range));
        u.is = Is::Living, u.seen = true;
        w.drop(u);
        CHECK(w.take_out() && !w.space->keep(t.range));
        Range &r = t.range;
        w.gpu->forget(w.out_first, w.out_last);
        w.space->forgotten(w.out);
        w.out = nullptr;
        t.is = Is::Living, t.page.clear(), t.seen = false;
        w.things.erase(u.first);
        CHECK(!w.space->keep(r) && w.space->enter(r, 0u, &w.next_page, 1u, Access::Write) == Error::Closed);
        CHECK(w.space->reserve(r, GB, 4u * K16, false) == Error::Ok && w.enter(t, 0u, 4u) == Error::Ok);
        w.chain(), w.check_all(), w.drain(), w.close();
    }
    CASE("the page behind") { /* belongs to the range, can only be read, and comes and goes with it */
        for (const uint32_t pages : {1u, 127u, 128u, 300u, 512u}) { /* up to the end of a table, and over several. 512 fill the four tables that come at once. Each in a new space: no tables are left over */
            World w(8u);
            Range r;
            std::vector<uint64_t> p(pages);
            for (auto &x : p)
                x = w.page();
            const uint64_t zeros = w.page(), end = GB + uint64_t{pages} * K16;
            CHECK(w.space->reserve(r, GB, uint64_t{pages} * K16, false, true) == Error::Ok && r.size() == uint64_t{pages} * K16 && r.bytes == r.size() + K16);
            Range other;
            CHECK(w.space->reserve(other, end, K16, false) == Error::BadArgument);
            CHECK(w.space->enter(r, K16, p.data(), pages, Access::Write, &zeros) == Error::BadArgument); /* it would be one page too far */
            const uint64_t odd = zeros + 8u;
            CHECK(w.space->enter(r, 0u, p.data(), pages, Access::Write, &odd) == Error::BadArgument);
            CHECK(w.space->enter(r, 0u, p.data(), pages, Access::Write, &zeros) == Error::Ok);
            for (uint32_t i = 0u; i < pages; ++i)
                CHECK(w.gpu->walk(GB + i * K16, false) == (p[i] | flags_of(Access::Write)));
            CHECK(w.gpu->walk(end, false) == (zeros | flags_of(Access::Read)) && !w.gpu->walk(end + K16, false));
            uint64_t a, b;
            Range *list;
            w.space->retire(r, 0u);
            CHECK(w.space->due(0u, a, b, list) && list == &r && a <= GB && b >= end + K16 - 1u && !w.gpu->walk(end, false));
            w.gpu->forget(a, b), w.space->forgotten(list);
            CHECK(w.space->reserve(other, end, K16, false) == Error::Ok && w.space->cancel(other));
            w.drain(), w.close();
        }
    }
    CASE("a freed heap still grows until nobody uses it") {
        World w(6u);
        Thing &h = *w.create(4u * GB, 8u * MB, true);
        CHECK(w.enter(h, 2u * MB, 128u) == Error::Ok);
        w.accepted = 1u;
        w.retire(h);
        CHECK(!w.take_out());
        w.heap_at(4u * GB), w.heap_at(4u * GB + 3u * MB);
        CHECK(w.enter(h, 0u, 128u) == Error::Ok);
        w.chain(), w.heap_at(4u * GB);
        w.done = 1u;
        CHECK(w.take_out() && w.enter(h, 4u * MB, 128u) == Error::Closed);
        w.heap_at(4u * GB);
        w.drain(), w.close();
    }
    CASE("10,000 small ones: batches, and short turns with the lock") {
        World w(7u);
        for (uint64_t i = 0u; i < 10'000u; ++i)
            CHECK(w.enter(*w.create(GB + i * 3u * MB, K16, false), 0u, 1u) == Error::Ok);
        w.check_all();
        for (auto &[a, t] : w.things)
            w.retire(*t);
        uint32_t batches = 0u;
        for (; w.things.size(); ++batches) {
            uint64_t before = w.os.locked;
            CHECK(w.take_out() && w.os.locked - before >= 256u / 16u - 1u);
            uint64_t a, b;
            Range *second;
            CHECK(!w.space->due(~0ull, a, b, second) && !second); /* only one at a time */
            w.finish();
            before = w.os.locked;
            const size_t n = w.things.size();
            w.finish();
            CHECK(w.os.locked - before >= (n - w.things.size()) / 16u);
            if (w.things.size() < 256u) break;
        }
        CHECK(batches >= 10'000u / 256u - 1u);
        w.drain(), w.close();
    }
    CASE("256 in one table: short turns too") {
        World w(9u);
        for (uint64_t i = 0u; i < 256u; ++i)
            CHECK(w.enter(*w.create(GB + i * K16, K16, false), 0u, 1u) == Error::Ok);
        for (auto &[a, t] : w.things)
            w.retire(*t);
        CHECK(w.take_out());
        w.finish();
        const uint64_t before = w.os.locked;
        w.finish();
        CHECK(w.things.empty() && w.os.locked - before >= 16u);
        w.close();
    }
    CASE("freed and taken out in each gap of enter") {
        for (const bool heap : {false, true}) {
            uint32_t closed = 0u, busy = 0u;
            for (uint64_t n = 1u;; ++n) {
                World w(10u);
                Thing &t = *w.create(2u * GB, heap ? 2u * MB : 300u * K16, heap);
                bool came = false, out = false;
                w.os.gap = n;
                w.os.other = [&] { came = true, w.retire(t), out = w.take_out(); };
                const uint64_t wakes = w.os.wakes;
                const Error e = w.enter(t, 0u, heap ? 128u : 300u);
                if (!came) {
                    CHECK(e == Error::Ok && closed && (heap || busy));
                    w.os.gap = 0u;
                    w.drain(), w.close();
                    break;
                }
                CHECK(e == Error::Ok || e == Error::Closed);
                closed += e == Error::Closed;
                if (!out) ++busy, CHECK(e == Error::Ok && w.os.wakes > wakes && w.take_out()); /* its entries were being written. The finisher is called again */
                w.chain(), w.check_all();
                w.drain(), w.close();
            }
        }
    }
    CASE("others use the free tables, or bring the same ones, in each gap of enter") {
        for (const uint64_t place : {GB + 2u * MB, GB + 40u * MB, 600u * GB})
            for (uint64_t n = 1u;; ++n) {
                World w(11u);
                CHECK(w.enter(*w.create(GB, K16, false), 0u, 1u) == Error::Ok); /* leaves three free tables of the last level */
                Thing &t = *w.create(GB + 2u * MB + K16, 5u * 128u * K16, false);
                bool came = false;
                w.os.gap = n;
                w.os.other = [&] {
                    came = true;
                    CHECK(w.enter(*w.create(place, K16, false), 0u, 1u) == Error::Ok);
                    for (uint64_t i = 1u; i <= 3u; ++i)
                        CHECK(w.enter(*w.create(place + i * 700u * MB, K16, false), 0u, 1u) == Error::Ok);
                };
                CHECK(w.enter(t, 0u, 5u * 128u) == Error::Ok);
                w.os.gap = 0u;
                w.chain(), w.check_all(), w.drain(), w.close();
                if (!came) {
                    CHECK(n > 2u);
                    break;
                }
            }
    }
    CASE("new ones and kept ones in each gap of the finisher") {
        uint32_t kept = 0u;
        for (uint64_t n = 1u;; ++n) {
            World w(12u);
            for (uint64_t i = 0u; i < 60u; ++i)
                CHECK(w.enter(*w.create(GB + i * 2u * K16, K16, false), 0u, 1u) == Error::Ok);
            for (uint64_t i = 0u; i < 60u; ++i)
                w.retire(*w.at(GB + i * 2u * K16));
            bool came = false;
            w.os.gap = n;
            w.os.other = [&] {
                came = true;
                CHECK(w.enter(*w.create(GB + 31u * K16, K16, false), 0u, 1u) == Error::Ok);
                CHECK(w.enter(*w.create(9u * GB, K16, false), 0u, 1u) == Error::Ok);
                uint64_t a, b;
                Range *list;
                if (Thing *const t = w.at(GB + 118u * K16); t && t->is == Is::Retiring && w.space->keep(t->range)) t->is = Is::Living, ++kept;
                if (!w.out) return;
                Thing &late = *w.at(9u * GB);
                w.retire(late);
                if (!w.space->due(w.done, a, b, list)) return;
                for (const Range *r = w.out; r; r = r->next) /* only after the last batch is finished */
                    CHECK(!r->state);
                CHECK(list == &late.range && !list->next);
                w.gpu->forget(a, b);
                w.space->forgotten(list);
                w.give_back(late);
            };
            CHECK(w.take_out());
            w.finish(), w.finish();
            w.chain(), w.check_all();
            w.os.gap = 0u;
            w.drain(), w.close();
            if (!came) break;
        }
        CHECK(kept);
    }
    CASE("tables are used again, wherever the next memory lies") {
        World w(8u);
        for (uint64_t i = 1u; i <= 2'000u; ++i) {
            Thing &t = *w.create(i * 60u * GB, 2u * K16, false);
            CHECK(w.enter(t, 0u, 2u) == Error::Ok);
            w.chain(), w.look(t.first, true);
            w.drain();
        }
        CHECK(w.os.most_pages <= 4u);
        w.close();
    }
    g_case = "";
}

/* ---- Threads ---- */

struct Shared {
    /* A physical page of 16 KB says whose it is: the GPU address it is mapped at, 0: nobody's */
    static constexpr uint64_t kFirst = 0x8000'0000u, kCount = 65536u;
    std::vector<std::atomic<uint64_t>> owner = std::vector<std::atomic<uint64_t>>(kCount);
    std::atomic<uint64_t> at{0u};
    uint64_t take(uint64_t va) {
        for (;;) {
            const uint64_t n = at++ % kCount;
            uint64_t none = 0u;
            if (owner[n].compare_exchange_strong(none, va)) return kFirst + n * K16;
        }
    }
    void back(uint64_t pa, uint64_t va) { CHECK(owner[(pa - kFirst) / K16].exchange(0u) == va); }
};
struct Object2 {
    Range range{};
    uint64_t first = 0u;
    std::vector<uint64_t> page; /* by 16 KB, 0: none */
    std::atomic<uint32_t> references{1u};
    std::atomic<bool> gone{false};
};
struct Job {
    uint64_t va, pa;
};

[[maybe_unused]] static void threads(double seconds) {
    OwnOs os;
    TestSpace space;
    CHECK(space.init(os, 40u));
    os.fail_one_in = 9u;
    Shared ram;
    std::atomic<bool> stop{false}, callers_done{false}, gpu_done{false};
    std::mutex m;
    std::condition_variable turn;
    std::vector<Job> jobs; /* under m */
    uint64_t accepted = 0u, done = 0u;
    bool want = false;
    uint64_t want_first = 0u, want_last = 0u;
    std::atomic<uint64_t> n_made{0u}, n_kept{0u}, n_again{0u}, n_jobs{0u}, n_closed{0u}, n_memory{0u}, n_busy{0u}, n_freed{0u}, n_pieces{0u}, n_found{0u};

    auto let_go = [&](Object2 &o) { /* the last reference gives the pages back */
        if (o.references.fetch_sub(1u) != 1u) return;
        for (size_t i = 0u; i < o.page.size(); ++i)
            if (o.page[i]) ram.back(o.page[i], o.first + i * K16);
        o.gone = true;
    };
    auto caller = [&](uint64_t who) {
        Random random{who * 977u};
        while (!stop) {
            auto o = std::make_unique<Object2>();
            const bool heap = random.one_in(5u);
            const uint64_t unit = heap ? 2u * MB : K16, n = heap ? 1u + random.below(3u) : random.one_in(4u) ? 129u + random.below(200u) : 1u + random.below(5u);
            /* All in 32 MB, so that they share tables and get in each other's way */
            o->first = 4u * GB + random.below(32u * MB / unit) * unit;
            Error e = space.reserve(o->range, o->first, n * unit, heap);
            if (e != Error::Ok) {
                n_busy += e == Error::Busy;
                continue;
            }
            auto fill = [&](uint64_t offset, uint32_t count) {
                std::vector<uint64_t> p(count);
                for (uint32_t i = 0u; i < count; ++i)
                    p[i] = ram.take(o->first + offset + i * K16);
                const Error x = space.enter(o->range, offset, p.data(), count, Access::Write);
                for (uint32_t i = 0u; i < count; ++i)
                    if (x == Error::Ok) o->page[offset / K16 + i] = p[i];
                    else ram.back(p[i], o->first + offset + i * K16);
                n_memory += x == Error::NoMemory;
                return x;
            };
            auto submit = [&](uint64_t index) {
                std::lock_guard g(m);
                jobs.push_back({o->first + index * K16, o->page[index]}), ++accepted;
                turn.notify_all();
            };
            auto now = [&] {
                std::lock_guard g(m);
                return accepted;
            };
            auto free = [&] {
                space.retire(o->range, now());
                std::lock_guard g(m);
                turn.notify_all();
            };
            for (bool again = true; again;) {
                again = false;
                o->page.assign(n * unit / K16, 0u);
                if (heap) {
                    /* Freed while it still grows */
                    ++o->references;
                    if (fill(0u, 128u) == Error::Ok) submit(random.below(128u));
                    free();
                    for (uint64_t i = 1u; i < n; ++i) {
                        e = fill(i * 2u * MB, 128u);
                        CHECK(e == Error::Ok || e == Error::NoMemory || e == Error::Closed);
                        n_closed += e == Error::Closed, n_pieces += e == Error::Ok;
                    }
                    let_go(*o);
                } else {
                    e = fill(0u, uint32_t(n));
                    if (e != Error::Ok) {
                        CHECK(e == Error::NoMemory && space.cancel(o->range));
                        o->gone = true;
                        break;
                    }
                    ++n_made;
                    for (uint64_t i = random.below(3u); i; --i)
                        submit(random.below(n));
                    free();
                    while (random.one_in(2u) && space.keep(o->range)) {
                        ++n_kept;
                        submit(random.below(n));
                        free();
                    }
                }
                while (!o->gone)
                    std::this_thread::yield();
                if (!heap && random.one_in(3u)) { /* the same Range once more, where it was or a page further */
                    o->gone = false, o->references = 1u;
                    o->range.next = nullptr;
                    if (space.reserve(o->range, o->first, n * unit, false) == Error::Ok) ++n_again, again = true;
                }
            }
        }
    };
    /* Walks at any time, believes what it knows, and checks at each step that the page is still the address's own */
    auto graphics = [&] {
        Random random{4711u};
        Gpu gpu{os, space.root(), {}};
        auto see = [&](uint64_t va) {
            const uint64_t entry = gpu.walk(va);
            if (!entry) return uint64_t{0u};
            const uint64_t pa = entry & 0xffff'ffff'c000u;
            CHECK((entry & ~0xffff'ffff'f000u) == kData && (entry >> 12 & 3u) == (va >> 12 & 3u));
            CHECK(ram.owner[(pa - Shared::kFirst) / K16] == (va & ~(K16 - 1u)));
            return pa;
        };
        for (;;) {
            std::vector<Job> now;
            {
                std::unique_lock g(m);
                turn.wait_for(g, std::chrono::microseconds(200), [&] { return want || !jobs.empty(); });
                if (want) {
                    gpu.forget(want_first, want_last);
                    want = false;
                    turn.notify_all();
                }
                now.swap(jobs);
            }
            if (now.empty() && gpu_done) break;
            uint64_t first, last;
            if (space.added(first, last)) gpu.forget(first, last);
            for (const Job &j : now)
                CHECK(see(j.va) == j.pa), ++n_jobs;
            for (int i = 0; i < 20; ++i) /* and what no job has asked for */
                (void)see(4u * GB + random.below(36u * MB));
            Range *r;
            uint32_t piece;
            bool there;
            if (space.heap_at(4u * GB + random.below(36u * MB), r, piece, there)) CHECK(piece < 3u), n_found += there;
            std::lock_guard g(m);
            done += now.size();
            turn.notify_all();
        }
    };
    auto finisher = [&] {
        for (;;) {
            uint64_t to, first, last;
            const bool ends = callers_done;
            {
                std::lock_guard g(m);
                to = done;
            }
            Range *list;
            if (!space.due(to, first, last, list)) {
                if (ends) break;
                std::unique_lock g(m);
                turn.wait_for(g, std::chrono::microseconds(200));
                continue;
            }
            {
                std::unique_lock g(m);
                want = true, want_first = first, want_last = last;
                turn.notify_all();
                turn.wait(g, [&] { return !want; });
            }
            space.forgotten(list);
            while (list) {
                Object2 &o = *reinterpret_cast<Object2 *>(reinterpret_cast<char *>(list) - offsetof(Object2, range));
                list = list->next;
                ++n_freed;
                let_go(o);
            }
        }
    };
    std::vector<std::thread> callers;
    for (uint64_t i = 1u; i <= 4u; ++i)
        callers.emplace_back(caller, i);
    std::thread g(graphics), f(finisher);
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    stop = true;
    for (auto &t : callers)
        t.join();
    callers_done = true;
    f.join();
    gpu_done = true;
    g.join();
    for (auto &o : ram.owner)
        CHECK(!o);
    space.destroy();
    CHECK(!os.pages && os.blocks.empty());
    CHECK(n_made && n_kept && n_again && n_jobs && n_memory && n_pieces && n_freed && n_found);
    printf("threads %.0f s: %llu made, %llu chains, %llu kept, %llu ranges used again, %llu pieces, %llu too late, %llu without memory, %llu busy, %llu freed: ok\n", seconds,
           (unsigned long long)n_made, (unsigned long long)n_jobs, (unsigned long long)n_kept, (unsigned long long)n_again, (unsigned long long)n_pieces,
           (unsigned long long)n_closed, (unsigned long long)n_memory, (unsigned long long)n_busy, (unsigned long long)n_freed);
}

[[maybe_unused]] static void speed() {
    using Clock = std::chrono::steady_clock;
    const auto us = [](Clock::time_point a) { return std::chrono::duration<double, std::micro>(Clock::now() - a).count(); };
    OwnOs os;
    TestSpace s;
    CHECK(s.init(os, 40u));
    std::vector<uint64_t> p(65536u);
    for (size_t i = 0u; i < p.size(); ++i)
        p[i] = (i + 1u) * K16;
    Range big{};
    CHECK(s.reserve(big, 4u * GB, GB, false) == Error::Ok);
    auto t = Clock::now();
    CHECK(s.enter(big, 0u, p.data(), 65536u, Access::Write) == Error::Ok);
    printf("1 GB: enter %.0f us", us(t));
    s.retire(big, 0u);
    uint64_t a, b, n = 0u;
    Range *list;
    t = Clock::now();
    CHECK(s.due(0u, a, b, list));
    printf(", due %.0f us", us(t)), t = Clock::now();
    s.forgotten(list);
    printf(", forgotten %.0f us\n", us(t));
    std::vector<Range> small(65536u);
    t = Clock::now();
    for (auto &r : small)
        CHECK(s.reserve(r, 8u * GB + n++ * 2u * K16, K16, false) == Error::Ok && s.enter(r, 0u, p.data(), 1u, Access::Write) == Error::Ok);
    printf("65,536 of 16 KB: made %.2f us each", us(t) / 65536.);
    for (auto &r : small)
        s.retire(r, 0u);
    t = Clock::now();
    while (s.due(0u, a, b, list))
        s.forgotten(list);
    printf(", freed %.2f us each\n", us(t) / 65536.);
    s.destroy();
}

/* ---- With the real registers' code, on the model. It ends the test if a page is given back that a translation, a walk or a table still leads to ---- */

struct Rig {
    using Os = g57test::TestOs;
    static constexpr uint32_t kSpace = 1u;
    g57test::Chooser choose;
    g57test::Model model{choose};
    Os os{model};
    Hardware<Os::Region, Os> hw{os.region, os};
    g57test::PlainSpace kernel{model};
    std::unique_ptr<Space<Os>> space = std::make_unique<Space<Os>>();
    Fault fault{};
    uint64_t pieces = 0u;

    explicit Rig(uint64_t seed) : choose(seed) {
        const g57test::Job dummy = g57test::script_job({});
        model.cpu_write(kernel.add(GB), dummy.data(), sizeof(dummy));
        CHECK(os.power(true));
        CHECK(space->init(os, 40u));
        start();
    }
    void start() { CHECK(hw.start(kernel.root(), GB) == Start::Ok && hw.open(kSpace, space->root())); }
    /* How the chain at `head` ends. 0: with a page fault, in `fault`, and the space was closed and opened again for it */
    uint32_t chain(uint64_t head) {
        uint64_t first, last;
        if (space->added(first, last)) CHECK(hw.added(kSpace, first, last));
        CHECK(hw.begin(kOther, kSpace, head));
        for (;;) {
            (void)os.until(reg::kJobRaw, 0x10001u << kOther, 50u);
            const Ended e = hw.collect(kOther);
            if (e.ended) return e.status;
            if (!(hw.faults() & 0x10001u << kSpace)) continue;
            fault = hw.fault(kSpace);
            Range *r;
            uint32_t piece;
            bool there;
            if (fault.translation() && space->heap_at(fault.address, r, piece, there)) {
                uint64_t p[128];
                Heap &h = reinterpret_cast<Heap &>(Os::object_of(*r));
                if (!there) CHECK(os.heap_piece(h, piece, p) && space->enter(*r, piece * 2u * MB, p, 128u, Access::Write) == Error::Ok), ++pieces;
                CHECK(hw.repaired(kSpace, r->first + piece * 2u * MB, r->first + (piece + 1u) * 2u * MB - 1u));
                continue;
            }
            (void)hw.stop(kOther, true);
            CHECK(hw.close(kSpace));
            Ended end{};
            for (int i = 0; i < 100 && !end.ended; ++i)
                (void)os.until(reg::kJobRaw, 0x10001u << kOther, 50u), end = hw.collect(kOther);
            if (!end.ended || end.status == status::kBusFault) start();
            else hw.clear_fault(kSpace), CHECK(hw.open(kSpace, space->root()));
            return 0u;
        }
    }
    Memory *make(uint64_t at, uint64_t bytes, Access access) {
        Memory *const m = os.make_memory(bytes, G57_WRITE_COMBINED);
        CHECK(m);
        const auto pages = os.pages_of(m->object);
        const Error e = space->reserve(m->range, at, bytes, false);
        if (e == Error::Ok) CHECK(space->enter(m->range, 0u, pages.data(), uint32_t(pages.size()), access) == Error::Ok);
        else release(os, m->object);
        return e == Error::Ok ? m : nullptr;
    }
    bool give_back(uint64_t done_to) {
        uint64_t first, last;
        Range *list;
        if (!space->due(done_to, first, last, list)) return false;
        return flush(first, last), finish(list), true;
    }
    void flush(uint64_t first, uint64_t last) { CHECK(hw.removed(kSpace, first, last)); }
    void finish(Range *list) {
        space->forgotten(list);
        while (list) {
            Range &r = *list;
            list = r.next;
            os.retired(r);
        }
    }
    void end() {
        while (give_back(~0ull)) {}
        CHECK(hw.close(kSpace));
        space->destroy();
        CHECK(hw.close(kKernelSpace));
        kernel.destroy();
        CHECK(hw.stop() && os.power(false));
        os.nothing_left(1u);
    }
};

[[maybe_unused]] static void rights() {
    CASE("the model: who may do what, at both ends of the addresses") {
        for (const uint64_t place : {uint64_t{G57_LOWEST}, 4u * GB, uint64_t{G57_HIGHEST - 2u * K16}})
            for (const Access access : {Access::Write, Access::Read, Access::Execute})
                for (const int what : {0, 1, 2}) { /* read, write, execute */
                    Rig g(uint64_t(what) + 1u);
                    Memory *const m = g.make(place, 2u * K16, access), *const jobs = g.make(8u * GB, K16, Access::Write);
                    g57test::Script s{};
                    (what == 1 ? s.write : s.read) = place + K16 + 4096u;
                    s.flags = what == 2 ? uint32_t{g57test::Script::Execute} : 0u;
                    g.os.write(*jobs, 0u, g57test::script_job(s));
                    const bool good = what == 0 || (what == 1 ? access == Access::Write : access == Access::Execute);
                    const uint32_t status = g.chain(8u * GB);
                    CHECK(good ? status == status::kDone : !status && !g.fault.translation() && g.fault.address / K16 == place / K16 + 1u);
                    g.space->retire(m->range, 0u), g.space->retire(jobs->range, 0u);
                    g.end();
                }
    }
    CASE("the model: a heap grows under a chain, also after it was freed") {
        for (uint64_t seed = 1u; seed <= 20u; ++seed) {
            g_seed = seed;
            Rig g(seed);
            Heap *const h = g.os.make_heap(8u * MB);
            CHECK(g.space->reserve(h->range, 6u * GB, 8u * MB, true) == Error::Ok);
            Memory *const jobs = g.make(8u * GB, K16, Access::Write);
            g57test::Script s{};
            s.tasks = 4u, s.write = 6u * GB, s.step = 2u * MB;
            const auto again = [&] { /* its header says that it is done, so it is written anew */
                g.os.write(*jobs, 0u, g57test::script_job(s));
                return g.chain(8u * GB);
            };
            if (seed % 2u) g.space->retire(h->range, 1u);
            CHECK(again() == status::kDone && g.pieces == 4u);
            CHECK(!g.give_back(0u) && again() == status::kDone && g.pieces == 4u);
            if (!(seed % 2u)) g.space->retire(h->range, 1u);
            CHECK(g.give_back(1u) && !again() && g.fault.address == 6u * GB);
            g.space->retire(jobs->range, 1u);
            g.end();
        }
    }
    g_case = "";
}

/* Three programs' threads of one connection, the GPU's and the finisher, as fibers that change at each lock */
[[maybe_unused]] static void on_model(uint64_t seed) {
    g_seed = seed, g_case = "on the model";
    Rig g(seed);
    std::vector<uint64_t> jobs;
    uint64_t accepted = 0u, done = 0u, first = 0u, last = 0u, good = 0u;
    bool want = false, idle = false;
    uint32_t left = 3u;
    g.os.run([&] {
        const auto wait = [&](auto ready) { g.os.wait_for(ready, 10'000'000u); };
        std::vector<uint32_t> fibers;
        fibers.push_back(g.os.spawn("GPU", [&] {
            for (;;) {
                wait([&] { return want || !jobs.empty() || idle; });
                if (want) g.flush(first, last), want = false;
                else if (!jobs.empty()) {
                    const uint64_t head = jobs.front();
                    jobs.erase(jobs.begin());
                    CHECK(g.chain(head) == status::kDone);
                    ++done;
                } else return;
            }
        }));
        fibers.push_back(g.os.spawn("finisher", [&] {
            for (;;) {
                const bool ends = !left;
                Range *list;
                if (g.space->due(done, first, last, list)) {
                    want = true;
                    wait([&] { return !want; });
                    g.finish(list);
                } else if (ends) break;
                else g.os.delay(20u);
                g.os.delay(1u);
            }
            idle = true;
        }));
        for (uint64_t who = 0u; who < 3u; ++who)
            fibers.push_back(g.os.spawn("program", [&, who] {
                Random random{seed * 31u + who};
                for (int i = 0; i < 12; ++i) {
                    /* A chain, and what it writes to, close together and where others have just been */
                    const uint64_t at = 5u * GB + random.below(400u) * K16, to = 5u * GB + random.below(400u) * K16, n = 1u + random.below(200u);
                    Memory *const job = g.make(at, K16, Access::Write);
                    if (!job) continue;
                    Memory *const target = g.make(to, n * K16, Access::Write);
                    if (target) {
                        const uint64_t offset = random.below(n * K16 / 8u) * 8u, value = random.next();
                        g.os.write(*job, 0u, g57test::value_job(to + offset, value));
                        const uint64_t number = ++accepted;
                        jobs.push_back(at);
                        const bool early = random.one_in(2u); /* freed while the GPU uses it, and the handle's reference is not the only one */
                        retain(target->object);
                        if (early) g.space->retire(target->range, accepted);
                        wait([&] { return done >= number; });
                        CHECK(g.os.template read<uint64_t>(*target, offset) == value);
                        ++good;
                        if (!early) g.space->retire(target->range, accepted);
                        release(g.os, target->object);
                    }
                    g.space->retire(job->range, accepted);
                }
                --left;
            }));
        for (const uint32_t n : fibers)
            g.os.join(n);
    });
    CHECK(good && !g.model.counts.faults);
    g.end();
    g_case = "";
}

int main(int argc, char **argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    const bool brief = mode == "short";
#ifdef THREADS
    threads(brief ? 4. : 30.);
#else
    if (mode == "speed") return speed(), 0;
    uint64_t from = 1u, to = brief ? 41u : 201u;
    if (mode == "random" && argc > 3) from = strtoull(argv[2], nullptr, 0), to = strtoull(argv[3], nullptr, 0);
    else {
        cases(), rights();
        for (uint64_t seed = 1u; seed <= (brief ? 30u : 300u); ++seed)
            on_model(seed);
    }
    for (uint64_t seed = from; seed < to; ++seed)
        random_run(seed, 2'000);
    printf("space: %u cases, %llu seeds of 2,000 steps, %llu looks of the GPU: ok\n", g_cases, (unsigned long long)(to - from), (unsigned long long)g_checks);
#endif
}
