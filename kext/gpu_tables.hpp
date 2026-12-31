// SPDX-License-Identifier: MIT
/* A program's page tables for the GPU, from single pages of 16 KB that lie anywhere in memory and come when they are needed, as in Linux. Malum's for
 * the Mali-G610 (g610_tables.hpp, whose entries and rules these have) want 3 MB in one piece, which macOS has no more soon after its start.
 * No macOS in here (gpu_test.cpp): whoever maps asks missing() and spare(), and brings pages with give() before.
 *
 * Arm DDI 0487B.a D4.3.1-3 and D4.4, stage 1, 4 KB granule, 48-bit addresses. Memory attributes from panthor_mmu.c, Linux v6.14, used under MIT.
 * Copyright 2019 Linaro, Ltd, Rob Herring <robh@kernel.org>
 * Copyright 2023 Collabora ltd. */
#pragma once
#include <stdint.h>

namespace astro::gpu {

/* All zero, and then init(). A map that fails takes back what it wrote. While the GPU has the tables, entries may only come, or go with a flush after it. */
class Tables {
  public:
    /* A table is 4 KB and its last level covers 2 MB. 512 are for the 1 GB that a program can map, the others for the tiler's memory and gaps */
    static constexpr uint32_t kPage = 16384u, kEach = kPage / 4096u, kMost = 768u, kPages = kMost / kEach;

  private:
    static constexpr uint32_t kNone = ~0u;
    static constexpr uint64_t kSpace = 1ull << 48;
    struct Page {
        volatile uint64_t *cpu;
        uint64_t pa;
    } page_[kPages];           /* as they came: the table n is in page n / kEach */
    uint8_t order_[kPages];    /* by physical address */
    uint32_t pages_, used_;    /* tables that were ever in use */
    uint64_t limit_;
    uint16_t free_[kMost];     /* empty tables of the last level. The first `ready_` can be used again, the others only after a flush */
    uint32_t ready_, count_;
    uint32_t dirty_[kMost / 32u]; /* tables that were written since clean() */

    volatile uint64_t *table(uint32_t n) const noexcept { return page_[n / kEach].cpu + n % kEach * 512u; }
    uint64_t address(uint32_t n) const noexcept { return page_[n / kEach].pa + n % kEach * 4096u; }
    void write(uint32_t n, uint32_t entry, uint64_t value) noexcept {
        table(n)[entry] = value;
        dirty_[n / 32u] |= 1u << n % 32u;
    }
    /* The first place in order_ whose page ends behind `pa` */
    uint32_t place(uint64_t pa) const noexcept {
        uint32_t from = 0u, to = pages_;
        while (from < to) {
            const uint32_t middle = (from + to) / 2u;
            if (page_[order_[middle]].pa + kPage <= pa) from = middle + 1u;
            else to = middle;
        }
        return from;
    }
    /* The table that an entry points to */
    uint32_t follow(uint64_t entry) const noexcept {
        const uint64_t pa = entry & ~4095ull;
        if ((entry & 4095u) != 3u) return kNone;
        const uint32_t at = place(pa);
        if (at == pages_ || pa < page_[order_[at]].pa) return kNone;
        const uint32_t n = order_[at] * kEach + uint32_t((pa - page_[order_[at]].pa) / 4096u);
        return n < used_ ? n : kNone;
    }
    uint32_t allocate() noexcept {
        uint32_t n = used_;
        if (ready_) {
            n = free_[--ready_];
            free_[ready_] = free_[--count_];
        } else if (used_ == pages_ * kEach)
            return kNone;
        else
            ++used_;
        for (uint32_t i = 0u; i < 512u; ++i)
            table(n)[i] = 0u;
        dirty_[n / 32u] |= 1u << n % 32u;
        return n;
    }
    static uint32_t index(uint64_t va, uint32_t shift) noexcept { return uint32_t(va >> shift) & 511u; }
    /* The table whose entries cover 1 << `shift` bytes each at `va` */
    uint32_t find(uint64_t va, uint32_t shift) const noexcept {
        uint32_t n = used_ ? 0u : kNone;
        for (uint32_t s = 39u; n != kNone && s > shift; s -= 9u)
            n = follow(table(n)[index(va, s)]);
        return n;
    }

  public:
    void init(uint32_t pa_bits) noexcept { limit_ = pa_bits >= 32u && pa_bits <= 48u ? 1ull << pa_bits : 0u; }

    /* Another page, which nobody else can reach. It stays until the program ends. The first one gives the root */
    bool give(volatile uint64_t *cpu, uint64_t pa) noexcept {
        if (!cpu || !pa || (reinterpret_cast<uintptr_t>(cpu) | pa) & (kPage - 1u) || pages_ == kPages || pa >= limit_ || limit_ - pa < kPage) return false;
        const uint32_t at = place(pa);
        if (at < pages_ && page_[order_[at]].pa < pa + kPage) return false;
        for (uint32_t i = pages_; i > at; --i)
            order_[i] = order_[i - 1u];
        order_[at] = uint8_t(pages_);
        page_[pages_++] = {cpu, pa};
        return used_ || allocate() == 0u;
    }

    /* How many tables map() needs that are not there yet, and how many it can have */
    uint32_t missing(uint64_t va, uint64_t bytes) const noexcept {
        uint32_t n = used_ ? 0u : 1u;
        if (!bytes || va >= kSpace || bytes > kSpace - va) return n;
        for (uint32_t shift = 39u; shift > 12u; shift -= 9u)
            for (uint64_t i = va >> shift; i <= (va + bytes - 1u) >> shift; ++i)
                if (find(i << shift, shift - 9u) == kNone && ++n > kMost) return n;
        return n;
    }
    uint32_t spare() const noexcept { return ready_ + pages_ * kEach - used_; }

    bool map(uint64_t va, uint64_t pa, uint64_t bytes, bool writable, bool executable, bool uncached) noexcept {
        if (!used_ || !bytes || (va | pa | bytes) & 4095u || va >= kSpace || bytes > kSpace - va || pa >= limit_ || bytes > limit_ - pa) return false;
        if (const uint32_t at = place(pa); at < pages_ && page_[order_[at]].pa < pa + bytes) return false; /* no program reaches its tables */
        /* AF, AP[1] (unprivileged), AP[2] (read only), UXN and AttrIndx 0 write-back, 1 not cached. With AS_MEMATTR[0]=0x8f, SH_IS shares
         * write-back data within the GPU. Its bus is not coherent with the CPU's caches */
        const uint64_t flags = 3u | 1u << 10 | 1u << 6 | (writable ? 0u : 1u << 7) | (executable ? 0u : 1ull << 54) | (uncached ? 4u : 3u << 8);
        const uint64_t start = va;
        for (; bytes; va += 4096u, pa += 4096u, bytes -= 4096u) {
            uint32_t n = 0u;
            for (uint32_t shift = 39u; n != kNone && shift > 12u; shift -= 9u) {
                const uint64_t entry = table(n)[index(va, shift)];
                uint32_t next = follow(entry);
                if (!entry && (next = allocate()) != kNone) write(n, index(va, shift), address(next) | 3u);
                n = next;
            }
            if (n == kNone || table(n)[index(va, 12u)]) {
                remove(start, va - start);
                return false;
            }
            write(n, index(va, 12u), pa | flags);
        }
        return true;
    }

    /* Before the physical pages are given back, the GPU has to forget them. After that comes flushed(), which makes the tables usable again that this
     * has emptied */
    void remove(uint64_t va, uint64_t bytes) noexcept {
        if ((va | bytes) & 4095u || va >= kSpace || bytes > kSpace - va) return;
        for (; bytes; va += 4096u, bytes -= 4096u) {
            const uint32_t parent = find(va, 21u), n = parent == kNone ? kNone : follow(table(parent)[index(va, 21u)]);
            if (n == kNone) continue;
            write(n, index(va, 12u), 0u);
            if (bytes != 4096u && index(va, 12u) != 511u) continue; /* look once, with the last page of this table that is removed */
            uint32_t i = 0u;
            while (i < 512u && !table(n)[i])
                ++i;
            if (i < 512u) continue;
            write(parent, index(va, 21u), 0u);
            free_[count_++] = uint16_t(n);
        }
    }
    void flushed() noexcept { ready_ = count_; }

    /* What the CPU's caches have to write to memory before the GPU may walk the tables: clean(address, bytes) */
    template <class Clean> void clean(Clean clean_cache) noexcept {
        for (uint32_t w = 0u; w < kMost / 32u; ++w)
            for (; dirty_[w]; dirty_[w] &= dirty_[w] - 1u)
                clean_cache(const_cast<uint64_t *>(table(w * 32u + uint32_t(__builtin_ctz(dirty_[w])))), 4096u);
    }
    uint64_t root() const noexcept { return used_ ? address(0u) : 0u; }
};

} // namespace astro::gpu
