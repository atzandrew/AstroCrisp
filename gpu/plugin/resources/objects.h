/* SPDX-License-Identifier: MIT */
/* Buffers, textures and heaps in plain C: what an object of Metal's holds one reference to. The .m files only translate between these and Metal's words */
#pragma once
#include <pthread.h>

#include "memory.h"

struct g57m_heap;
/* Where a resource's memory is from: its own, a part of a heap, or another resource's */
struct g57m_from {
    struct g57m_piece piece;     /* its own. 0 bytes: none */
    struct g57m_heap *heap;      /* kept */
    uint64_t at, bytes;          /* in the heap */
    _Atomic bool given;          /* the part went back to the heap already (makeAliasable) */
    _Atomic uint8_t state;       /* MTLPurgeableState, as far as only we know it */
    struct g57m_resource *under; /* kept: a surface's mapping, a buffer below a texture, a texture below a view */
};
struct g57m_buffer {
    struct g57m_resource resource;
    struct g57m_from from;
    uint64_t length;
    void (*done)(void *context, void *cpu, uint64_t bytes); /* of the program's own pages. Without a lock, once */
    void *context;
};
struct g57m_image {
    struct g57m_texture texture;
    struct g57m_from from;
    struct g57m_piece parts; /* what its entries point to */
    uint32_t entries;
};
struct g57m_heap {
    struct g57m_resource resource;
    struct g57m_piece piece;
    bool placement;
    pthread_mutex_t lock;
    struct g57m_gap { uint64_t from, to; } *gap; /* free, by address, never side by side. For an automatic heap */
    uint32_t gaps, room;
    uint64_t used;
};
enum { G57M_HEAP_ALIGN = 128, G57M_ROW_ALIGN = 64 };

/* What a new resource should be. 'from' is for those that don't have memory of their own; at most one of them */
struct g57m_want {
    enum g57m_place place;   /* SHARED, COMBINED or PRIVATE */
    bool tracked;
    struct g57m_heap *heap;
    uint64_t offset;         /* in a placement heap, or in 'under' */
    struct g57m_resource *under; /* a buffer or a surface's mapping */
};
/* All of these: one reference for the caller. NULL: no memory, or it doesn't fit there */
struct g57m_buffer *g57m_buffer_make(struct g57m_device *d, const struct g57m_want *w, uint64_t length);
/* The program's own pages. If it is NULL, 'done' isn't called */
struct g57m_buffer *g57m_buffer_import(struct g57m_device *d, bool tracked, void *cpu, uint64_t length, void (*done)(void *, void *, uint64_t), void *context);
struct g57m_heap *g57m_heap_make(struct g57m_device *d, const struct g57m_want *w, uint64_t bytes, bool placement);
uint64_t g57m_heap_used(struct g57m_heap *h);
uint64_t g57m_heap_largest(struct g57m_heap *h, uint64_t align); /* that still fits */
void g57m_from_alias(struct g57m_from *f); /* its part of an automatic heap may be given to others from now on */
/* 'state' and the result are MTLPurgeableState */
uint32_t g57m_purge(struct g57m_resource *r, struct g57m_from *f, uint32_t state);

/* ---- textures ---- */

/* As Metal says it */
struct g57m_look {
    uint32_t format, type, levels, samples, slices /* arrayLength */, usage;
    uint64_t width, height, depth;
    uint8_t swizzle[4];      /* MTLTextureSwizzle */
    bool memoryless;
    uint64_t row_bytes;      /* in a buffer or a surface. 0: it has its own memory, laid out as is best */
};
/* What becomes of it */
struct g57m_plan {
    const struct mali_format_info *format;
    struct mali_texture layout, stencil;
    struct mali_view view;
    uint64_t stencil_at, bytes; /* bytes: from the beginning to the last one in use */
    bool writes, targets, memoryless, any; /* what the usage asks for. 'any': it doesn't say */
};
/* NULL if it can be done, or else why not. The limits are those that the device tells */
const char *g57m_plan(struct g57m_device *d, const struct g57m_look *l, struct g57m_plan *to);
struct g57m_image *g57m_image_make(struct g57m_device *d, const struct g57m_want *w, const struct g57m_plan *p, uint32_t metal);
struct g57m_image *g57m_image_view(struct g57m_image *of, const struct g57m_plan *p, uint32_t metal);
/* A view as Metal says it, of a texture that looks as 'of'. 'levels' and 'slices' are first and count. NULL or why not */
struct g57m_range { uint64_t first, count; };
const char *g57m_plan_view(struct g57m_image *of, const struct g57m_look *look, uint32_t format, uint32_t type, struct g57m_range levels, struct g57m_range slices,
                           const uint8_t swizzle[4], float min_lod, struct g57m_plan *to);
/* Between the program's rows and the texture. Why not, or NULL. A layer is a slice, or a side of a cube */
struct g57m_box { uint64_t x, y, z, width, height, depth; };
const char *g57m_image_copy(struct g57m_image *t, bool store, const struct g57m_box *b, uint64_t level, uint64_t layer, void *rows, uint64_t row_bytes, uint64_t image_bytes);
