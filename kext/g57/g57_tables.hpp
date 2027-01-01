// SPDX-License-Identifier: MIT
/* A program's page tables for the GPU: 4 KB granule, 48-bit addresses, memory in pages of 16 KB (four entries each). Table memory comes in single pages
 * of 16 KB, four tables each, that lie anywhere, and there is no fixed maximum. Who calls this has the lock of the space, except where it says otherwise.
 *
 * The GPU may walk the tables at any time, also while they change. So every free table is all zero, and has been for everybody, before it can be used; an
 * entry goes from 0 to its value and back in one write each; and a table that was taken out is not touched before the GPU has forgotten it.
 * The CPU finds its way with its own pointers and never reads an entry: table memory is not cached.
 *
 * Arm DDI 0487B.a D4.3.1-3 and D4.4, stage 1, 4 KB granule, 48-bit addresses. Memory attributes from panthor_mmu.c, Linux v6.14, used under MIT.
 * Copyright 2019 Linaro, Ltd, Rob Herring <robh@kernel.org>
 * Copyright 2023 Collabora ltd. */
#pragma once
#include "g57_types.hpp"

namespace astro::g57 {

enum class Access : uint8_t { Write, Read, Execute }; /* never written and executed both */

/* All writes before this have reached memory, for the GPU too, before anything after it happens */
inline void written() noexcept {
#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

template <class Os> class Tables {
  public:
    static constexpr uint32_t kPieceShift = 21u, kPiecePages = 128u; /* what one table of the last level covers: 2 MB */
    enum Level : uint32_t { Upper, Last, kLevels };
    struct Need {
        uint32_t of[kLevels];
    };

  private:
    struct Table {
        volatile uint64_t *entry;
        uint64_t pa;
        Table *up, *next; /* the table that points here; in a list of free or old ones */
        Table **child;    /* 512, of the upper three levels */
        uint64_t here[2]; /* of the last level: a bit for each page of 16 KB that has its entries, or will have them at once */
        uint32_t index, children; /* where `up` has it; how many it has itself */
    };
    /* What belongs to 16 KB of table memory. Behind it are the pointers to children, if it is for the upper levels */
    struct Page {
        Page *next;
        TablePage memory;
        Table table[4];
    };

  public:
    /* Free tables with their pages. A caller collects one without the lock, and the space then takes it over */
    struct Stock {
        Page *pages;
        Table *free;
        uint32_t count;
    };

  private:
    Stock stock_[kLevels]{};
    Table *root_ = nullptr, *old_ = nullptr; /* `old_`: taken out, and the GPU may still walk them */
    uint64_t limit_ = 0u;

    static constexpr uint64_t size(uint32_t level) noexcept { return sizeof(Page) + (level == Upper ? 4u * 512u * sizeof(Table *) : 0u); }
    static uint32_t index(uint64_t va, uint32_t shift) noexcept { return uint32_t(va >> shift) & 511u; }
    static void write(Table &t, uint32_t entry, uint64_t value) noexcept { __atomic_store_n(&t.entry[entry], value, __ATOMIC_RELAXED); }
    static void clear(Table &t) noexcept {
        for (uint32_t i = 0u; i < 512u; ++i)
            write(t, i, 0u);
    }
    /* The table of the last level for `va`. If there is none, `shift` says how much the entry covers that is missing */
    Table *find(uint64_t va, uint32_t &shift) const noexcept {
        Table *t = root_;
        for (shift = 39u; t && shift > 12u; shift -= 9u)
            if (!(t = t->child[index(va, shift)])) return nullptr;
        return t;
    }
    /* Which of the pages `from` to `to` are in word `w` of Table::here */
    static uint64_t bits(uint32_t w, uint32_t from, uint32_t to) noexcept {
        const uint32_t a = from > w * 64u ? from : w * 64u, b = to < w * 64u + 64u ? to : w * 64u + 64u;
        return a < b ? ~0ull >> (64u - (b - a)) << (a - w * 64u) : 0u;
    }
    /* body(address, first and last + 1 of its pages) for each table of the last level that `count` pages need */
    template <class Body> static void pieces(uint64_t va, uint64_t count, Body body) noexcept {
        while (count) {
            const uint32_t from = uint32_t(va / G57_PAGE) % kPiecePages;
            const uint32_t n = count < kPiecePages - from ? uint32_t(count) : kPiecePages - from;
            body(va, from, from + n);
            va += uint64_t{n} * G57_PAGE, count -= n;
        }
    }

  public:
    bool init(Os &os, uint32_t pa_bits) noexcept {
        if (pa_bits < 32u || pa_bits > 48u) return false;
        limit_ = 1ull << pa_bits;
        Stock first[kLevels]{};
        if (!get(os, first[Upper], Upper, 1u)) {
            give_back(os, first);
            return false;
        }
        take_over(first);
        root_ = stock_[Upper].free;
        stock_[Upper].free = root_->next, --stock_[Upper].count;
        return true;
    }
    uint64_t root() const noexcept { return root_ ? root_->pa : 0u; }
    bool reachable(uint64_t pa) const noexcept { return pa && !(pa & (G57_PAGE - 1u)) && pa < limit_; }

    /* ---- Without the lock ---- */

    /* Fills `to` up to `count` tables. False: there is no memory, and what came is in `to` */
    bool get(Os &os, Stock &to, uint32_t level, uint32_t count) const noexcept {
        while (to.count < count) {
            Page *const p = static_cast<Page *>(os.allocate(size(level)));
            if (!p) return false;
            if (!os.table_page(p->memory)) {
                os.release(p, size(level));
                return false;
            }
            p->next = to.pages, to.pages = p;
            if (!reachable(p->memory.pa)) return false;
            for (uint32_t i = 0u; i < 4u; ++i) {
                Table &t = p->table[i];
                t.entry = p->memory.cpu + i * 512u, t.pa = p->memory.pa + i * 4096u;
                if (level == Upper) t.child = reinterpret_cast<Table **>(p + 1) + i * 512u;
                clear(t);
                t.next = to.free, to.free = &t, ++to.count;
            }
        }
        written();
        return true;
    }
    static void give_back(Os &os, Stock (&stock)[kLevels]) noexcept {
        for (uint32_t level = 0u; level < kLevels; ++level) {
            while (Page *const p = stock[level].pages) {
                stock[level].pages = p->next;
                os.release_table_page(p->memory);
                os.release(p, size(level));
            }
            stock[level] = {};
        }
    }

    /* ---- With it ---- */

    void take_over(Stock (&from)[kLevels]) noexcept {
        for (uint32_t level = 0u; level < kLevels; ++level) {
            while (Page *const p = from[level].pages) {
                from[level].pages = p->next;
                p->next = stock_[level].pages, stock_[level].pages = p;
            }
            while (Table *const t = from[level].free) {
                from[level].free = t->next;
                t->next = stock_[level].free, stock_[level].free = t;
            }
            stock_[level].count += from[level].count;
            from[level].count = 0u;
        }
    }
    /* How many free tables are missing for these pages. False: one of the pages has its entries already */
    bool missing(uint64_t va, uint64_t count, Need &need) const noexcept {
        need = {};
        bool good = true, begin = true;
        pieces(va, count, [&](uint64_t at, uint32_t from, uint32_t to) {
            uint32_t shift;
            if (const Table *const t = find(at, shift)) good = good && !(t->here[0] & bits(0u, from, to)) && !(t->here[1] & bits(1u, from, to));
            else {
                ++need.of[Last];
                /* An upper table counts with the first piece that lies in it */
                for (uint32_t s = shift; s > kPieceShift; s -= 9u)
                    if (begin || !(at & ((1ull << s) - 1u))) ++need.of[Upper];
            }
            begin = false;
        });
        for (uint32_t level = 0u; level < kLevels; ++level)
            need.of[level] = need.of[level] > stock_[level].count ? need.of[level] - stock_[level].count : 0u;
        return good;
    }
    /* After missing() has found nothing, in the same locked section: puts the tables there. They stay until remove() for these pages */
    void claim(uint64_t va, uint64_t count) noexcept {
        pieces(va, count, [&](uint64_t at, uint32_t from, uint32_t to) {
            Table *t = root_;
            for (uint32_t shift = 39u; shift > 12u; shift -= 9u) {
                const uint32_t i = index(at, shift);
                if (!t->child[i]) {
                    Stock &s = stock_[shift == kPieceShift ? Last : Upper];
                    Table *const n = s.free;
                    s.free = n->next, --s.count;
                    n->next = nullptr, n->up = t, n->index = i;
                    t->child[i] = n, ++t->children;
                    write(*t, i, n->pa | 3u);
                }
                t = t->child[i];
            }
            t->here[0] |= bits(0u, from, to), t->here[1] |= bits(1u, from, to);
        });
    }
    /* The entries of claimed pages. Also right without the lock: nobody else changes these entries or what leads to them */
    void enter(uint64_t va, const uint64_t *pages, uint64_t count, Access access) noexcept {
        /* Valid, accessed, AP[1] (unprivileged), SH_IS, which shares write-back data within the GPU, and AttrIndx 0. AP[2]: read only. UXN: not executed */
        const uint64_t flags = 3u | 1u << 10 | 1u << 6 | 3u << 8 | (access == Access::Write ? 0u : 1u << 7) | (access == Access::Execute ? 0u : 1ull << 54);
        pieces(va, count, [&](uint64_t at, uint32_t from, uint32_t to) {
            uint32_t shift;
            Table *const t = find(at, shift);
            for (; from < to; ++from, ++pages)
                for (uint32_t i = 0u; i < 4u; ++i)
                    write(*t, from * 4u + i, (*pages + i * 4096u) | flags);
        });
        written();
    }
    /* Takes out what is there from `va` on, up to `end` or the end of one table, and says where to go on */
    uint64_t remove(uint64_t va, uint64_t end) noexcept {
        uint32_t shift;
        Table *t = find(va, shift);
        if (t) shift = kPieceShift;
        const uint64_t next = ((va >> shift) + 1u) << shift, to = next < end ? next : end;
        if (!t) return to;
        const uint32_t from = uint32_t(va / G57_PAGE) % kPiecePages, until = from + uint32_t((to - va) / G57_PAGE);
        uint64_t gone[2];
        for (uint32_t w = 0u; w < 2u; ++w)
            gone[w] = t->here[w] & bits(w, from, until), t->here[w] &= ~gone[w];
        if (t->here[0] | t->here[1]) {
            for (uint32_t w = 0u; w < 2u; ++w)
                for (; gone[w]; gone[w] &= gone[w] - 1u)
                    for (uint32_t i = 0u; i < 4u; ++i)
                        write(*t, (w * 64u + uint32_t(__builtin_ctzll(gone[w]))) * 4u + i, 0u);
            return to;
        }
        /* Nobody needs the table any more: one write takes it out with all that is in it. The same for those above it */
        for (bool last = true; t != root_ && (last || !t->children); last = false) {
            Table *const up = t->up;
            write(*up, t->index, 0u);
            up->child[t->index] = nullptr, --up->children;
            t->next = old_, old_ = t;
            t = up;
        }
        return to;
    }
    /* Whether all of the 2 MB at `va` are there */
    bool full(uint64_t va) const noexcept {
        uint32_t shift;
        const Table *const t = find(va, shift);
        return t && !~(t->here[0] & t->here[1]);
    }

    /* After the GPU has forgotten all that was removed. Nobody may remove anything from clean_old(), which needs no lock, until reuse() returns false: all of
     * them are free again. It does `most` at a time */
    void clean_old() noexcept {
        for (Table *t = old_; t; t = t->next)
            clear(*t);
        written();
    }
    bool reuse(uint32_t most) noexcept {
        for (; old_ && most; --most) {
            Table *const t = old_;
            Stock &s = stock_[t->child ? Upper : Last];
            old_ = t->next;
            t->next = s.free, s.free = t, ++s.count;
        }
        return old_ != nullptr;
    }

    /* Everything back. The GPU can't reach it any more, and nobody else uses it */
    void destroy(Os &os) noexcept {
        give_back(os, stock_);
        root_ = old_ = nullptr;
    }
};

} // namespace astro::g57
