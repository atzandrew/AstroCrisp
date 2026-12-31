// SPDX-License-Identifier: MIT
/* gpu_tables.hpp on the computer, with pages that lie anywhere, and a GPU that sees only what was cleaned from the CPU's caches:
 *   clang++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined gpu_tables_test.cpp */
#include "gpu_tables.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <random>

using astro::gpu::Tables;
static void check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) std::exit(1);
}
#define MUST(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

struct Page { alignas(16384) uint64_t cpu[2048], ram[2048]; };
struct Program {
    std::map<uint64_t, std::unique_ptr<Page>> pages; /* by physical address */
    std::map<uint64_t, uint64_t> want;               /* address, entry's physical page | writable */
    std::unique_ptr<Tables> t{static_cast<Tables *>(std::calloc(1, sizeof(Tables)))};
    std::mt19937_64 random;
    explicit Program(uint64_t seed) : random(seed) { t->init(40); }
    ~Program() { std::free(t.release()); }
    /* Pages with others right beside them, too */
    bool give() {
        uint64_t pa;
        do pa = 0x40000000ull + random() % 512 * 16384;
        while (pages.count(pa));
        auto p = std::make_unique<Page>();
        std::memset(p->cpu, 0xa5, sizeof(p->cpu)), std::memset(p->ram, 0xa5, sizeof(p->ram)); /* as whoever had it before left it */
        if (!t->give(p->cpu, pa)) return false;
        pages[pa] = std::move(p);
        return true;
    }
    void clean() {
        t->clean([&](void *at, uint32_t bytes) {
            for (auto &[pa, p] : pages)
                if (at >= p->cpu && at < p->cpu + 2048) std::memcpy(reinterpret_cast<char *>(p->ram) + (static_cast<char *>(at) - reinterpret_cast<char *>(p->cpu)), at, bytes);
        });
    }
    uint64_t walk(uint64_t va) { /* as the GPU does it */
        uint64_t at = t->root();
        for (int shift = 39;; shift -= 9) {
            const auto p = pages.find(at & ~16383ull);
            MUST(p != pages.end());
            const uint64_t e = p->second->ram[(at & 16383) / 8 + (va >> shift & 511)];
            if (!(e & 1)) return 0;
            if (shift == 12) return e;
            MUST((e & 4095) == 3);
            at = e & ~4095ull;
        }
    }
    bool map(uint64_t va, uint64_t pa, uint64_t bytes, bool writable) {
        if (!t->map(va, pa, bytes, writable, false, false)) return false;
        for (uint64_t i = 0; i < bytes; i += 4096) want[va + i] = (pa + i) | writable;
        return true;
    }
    void remove(uint64_t va, uint64_t bytes) {
        t->remove(va, bytes);
        want.erase(want.lower_bound(va), want.lower_bound(va + bytes));
    }
    bool same() {
        clean();
        for (auto &[va, w] : want) {
            const uint64_t e = walk(va);
            if ((e & 0xfffffff000ull) != (w & ~4095ull) || (e >> 7 & 1) == (w & 1)) return false;
        }
        for (int i = 0; i < 2000; i++) /* and nothing else */
            if (const uint64_t va = random() % (i & 1 ? 1ull << 48 : 1ull << 33) & ~4095ull; !want.count(va) && walk(va)) return false;
        return true;
    }
};
constexpr uint64_t kMb = 1ull << 20, kRam = 0x100000000ull;

int main() {
    std::printf("%zu bytes for each program\n", sizeof(Tables));
    {
        Program p(1);
        check(!p.t->root() && !p.t->map(0, kRam, 4096, true, false, false) && p.t->missing(0, 0) == 1 && !p.t->spare(), "without a page there are no tables");
        check(p.give() && p.t->root() && p.t->spare() == 3 && p.t->missing(0, 0) == 0, "the first page has the root and three more");
        check(p.t->missing(0x100000, 4096) == 3 && p.t->missing(2 * kMb - 4096, 8192) == 4 && p.t->missing((1ull << 30) - 4096, 8192) == 5 && p.t->missing((1ull << 39) - 4096, 8192) == 6, "it says how many a range needs");
        const uint64_t table = p.pages.begin()->first;
        check(!p.map(0x100000, table, 4096, true) && !p.map(0x100000, table + 12288, 4096, true) && !p.map(0x100000, table - 4096, 8192, true) && !p.map(0x100000, table - 65536, 262144, false) && p.map(0x100000, table - 4096, 4096, true) && p.map(0x101000, table + 16384, 4096, true),
              "a program cannot map its tables, but what is beside them");
        check(!p.map(0x100000, kRam, 4096, true) && !p.map(1ull << 48, kRam, 4096, true) && !p.map(0, 1ull << 40, 4096, true) && !p.map(0x200800, kRam, 4096, true) && p.same(), "nor what is in use, too high or crooked");
        Page q;
        check(!p.t->give(q.cpu, table) && !p.t->give(q.cpu, table + 4096) && !p.t->give(q.cpu, 1ull << 40) && !p.t->give(q.cpu + 512, table + 65536), "wrong pages are refused");
    }
    { /* a shortage at each allocation there is: as if nothing had been tried */
        int shortages = 0;
        for (uint32_t pages = 1;; ++pages) {
            Program p(100 + pages);
            for (uint32_t i = 0; i < pages; ++i) MUST(p.give());
            const uint64_t va = (1ull << 39) - 20 * kMb;
            MUST(p.t->missing(va, 40 * kMb) == 24u);
            const bool enough = p.t->spare() >= 24u;
            MUST(p.map(va, kRam, 40 * kMb, true) == enough && p.same());
            if (enough) break;
            ++shortages;
            p.t->flushed();
            while (p.t->missing(va, 40 * kMb) > p.t->spare()) MUST(p.give());
            MUST(p.map(va, kRam, 40 * kMb, true) && p.same());
        }
        check(shortages == 6, "with too few pages a map takes everything back, and with more it works");
    }
    {
        Program p(3);
        while (p.t->missing(0, 4 * kMb) > p.t->spare()) MUST(p.give());
        MUST(p.map(0, kRam, 4 * kMb, true));
        const uint32_t before = p.t->spare();
        p.remove(0, 2 * kMb);
        check(p.t->spare() == before, "an emptied table waits for the GPU's flush");
        p.t->flushed();
        check(p.t->spare() == before + 1 && p.map(64 * kMb, kRam, 2 * kMb, false) && p.same(), "and is there again after it");
    }
    {
        Program p(4);
        uint32_t given = 0;
        while (p.give()) ++given;
        check(given == Tables::kPages && p.map(0, kRam, 1ull << 30, true) && p.same(), "with all its pages a program maps 1 GB");
        check(p.t->missing(1ull << 40, 1ull << 30) > p.t->spare() && !p.t->map(1ull << 40, kRam, 1ull << 30, true, false, false) && p.same(), "and not 2 GB");
    }
    for (uint64_t seed = 10; seed < 30; ++seed) {
        Program p(seed);
        std::map<uint64_t, uint64_t> ranges;
        for (int step = 0; step < 400; ++step) {
            if (p.random() % 5 < 3 || ranges.empty()) {
                const uint64_t bytes = (1 + p.random() % (p.random() % 4 ? 40 : 1500)) * 4096, base[] = {0, 1ull << 32, (1ull << 39) - 8 * kMb, 1ull << 47}, va = base[p.random() % 4] + p.random() % (16 * kMb) / 4096 * 4096;
                const auto next = p.want.lower_bound(va);
                const bool open = next == p.want.end() || next->first >= va + bytes;
                while (p.t->missing(va, bytes) > p.t->spare()) MUST(p.give());
                MUST(p.map(va, kRam + p.random() % 100000 * 4096, bytes, step & 1) == open);
                if (open) ranges[va] = bytes;
            } else {
                auto r = ranges.begin();
                std::advance(r, p.random() % ranges.size());
                p.remove(r->first, r->second);
                ranges.erase(r);
            }
            if (p.random() % 3) p.t->flushed();
            if (step % 20 == 0) MUST(p.same());
        }
        MUST(p.same());
        for (auto &[va, bytes] : ranges) p.remove(va, bytes);
        MUST(p.same() && p.want.empty());
    }
    check(true, "20 programs map and unmap at random, and the GPU sees just that");
}
