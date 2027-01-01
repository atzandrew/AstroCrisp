/* SPDX-License-Identifier: MIT */
/* What the files of resources/ have from each other */
#pragma once
#include "../g57m.h"

/* ---- memory.c ---- */

/* As g57m_take, but a piece that was used before keeps what was in it: for what is written anew anyway */
bool g57m_take_dirty(struct g57m_device *d, enum g57m_place place, uint64_t bytes, uint64_t align, struct g57m_piece *to);
/* Always a memory object of its own, whatever its size: for what can be purged or has pages of its own */
bool g57m_take_own(struct g57m_device *d, enum g57m_place place, uint64_t bytes, uint64_t align, struct g57m_piece *to);
/* A program's own pages, whole ones. 'writes' becomes false if the program itself may only read them */
bool g57m_take_import(struct g57m_device *d, void *cpu, uint64_t bytes, bool *writes, struct g57m_piece *to);
/* The one mapping of a surface for this right, with a reference. Its root is the same for both rights. NULL: no memory, or not allowed */
struct g57m_resource *g57m_take_surface(struct g57m_device *d, uint32_t surface, uint64_t bytes, bool writes);
/* All memory objects that the device has now, in bytes */
uint64_t g57m_memory_used(struct g57m_device *d);

/* What waits for its turn to be used again besides memory itself */
enum g57m_late { G57M_LATE_ADDRESSES, G57M_LATE_UNITS, G57M_LATE_ENTRIES, G57M_LATE_SAMPLER };
void g57m_late(struct g57m_device *d, enum g57m_late kind, void *slab, uint64_t first, uint64_t count);

/* ---- tables.c ---- */

struct g57m_tables_all *g57m_tables_open(struct g57m_device *d);
void g57m_tables_close(struct g57m_device *d, struct g57m_tables_all *t);
struct g57m_tables_all *g57m_memory_tables(struct g57m_device *d);
/* The entries of a view: its handle, or 0. 'parts' has room for mali_view_size() */
uint32_t g57m_describe(struct g57m_device *d, const struct mali_texture *t, const struct mali_view *v, bool writes, uint64_t pixels, struct mali_ptr parts);
/* From memory.c, with its lock held: nothing uses them any more */
void g57m_tables_entries_free(struct g57m_tables_all *t, uint32_t first, uint32_t count);
void g57m_tables_sampler_free(struct g57m_tables_all *t, uint32_t index);
struct g57m_sampler *g57m_sampler_make(struct g57m_device *d, const struct mali_sampler *s);

/* ---- rows of bits: 1 is taken ---- */

static inline bool g57m_bit(const uint64_t *b, uint32_t i) { return b[i / 64] >> (i % 64) & 1; }
/* The first 'count' free ones in a row from a multiple of 'align' on, at or after 'from' and before 'all'. 'all' if there are none */
static inline uint32_t g57m_bits_find(const uint64_t *b, uint32_t all, uint32_t from, uint32_t count, uint32_t align) {
    uint32_t at = (from + align - 1) & -align, free = 0;
    while (at + count <= all) {
        /* from the end back: the last one that is taken says where to go on */
        for (free = count; free; ) {
            const uint32_t i = at + free - 1, in = i % 64, n = in + 1 < free ? in + 1 : free; /* bits of this word that count */
            const uint64_t taken = b[i / 64] << (63 - in) >> (64 - n) << (64 - n); /* they are on top now */
            if (taken) { at = (i - (uint32_t)__builtin_clzll(taken) + align) & -align; break; }
            free -= n;
        }
        if (!free) return at;
    }
    return all;
}
static inline void g57m_bits_set(uint64_t *b, uint32_t first, uint32_t count, bool taken) {
    while (count) {
        const uint32_t in = first % 64, n = 64 - in < count ? 64 - in : count;
        const uint64_t mask = (n == 64 ? ~0ull : (1ull << n) - 1) << in;
        taken ? (b[first / 64] |= mask) : (b[first / 64] &= ~mask);
        first += n, count -= n;
    }
}
