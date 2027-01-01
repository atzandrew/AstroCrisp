/* SPDX-License-Identifier: MIT */
/* The blocks that a mali_pool takes from. They stay until all of them go back together */
#include <stdlib.h>

#include "memory.h"

enum { BLOCK = 64 << 10, ALIGN = 4096 };
struct g57m_block { struct g57m_block *next; struct g57m_piece piece; };

static void empty(struct g57m_blocks *b) { b->first = NULL, b->pool = (struct mali_pool){.more = g57m_blocks_more, .context = b}; }
void g57m_blocks_open(struct g57m_blocks *b, struct g57m_device *d, enum g57m_place place) {
    b->device = d, b->place = place;
    empty(b);
}
struct mali_ptr g57m_blocks_more(void *context, uint32_t size, uint32_t *got) {
    struct g57m_blocks *const b = context;
    const uint64_t bytes = size <= BLOCK ? BLOCK : ((uint64_t)size + ALIGN - 1) & -(uint64_t)ALIGN;
    struct g57m_block *const n = malloc(sizeof(*n));
    *got = 0;
    if (!n) return (struct mali_ptr){0};
    if (!g57m_take_dirty(b->device, b->place, bytes, ALIGN, &n->piece)) return free(n), (struct mali_ptr){0};
    n->next = b->first, b->first = n;
    *got = bytes > UINT32_MAX ? UINT32_MAX : (uint32_t)bytes;
    return (struct mali_ptr){n->piece.gpu, n->piece.cpu};
}
/* The pool forgets its last block as well, so the next one that takes from it gets a new block and never memory that is somebody else's by then */
void g57m_blocks_give_now(struct g57m_blocks *b) {
    struct g57m_block *n = b->first;
    empty(b);
    while (n) {
        struct g57m_block *const next = n->next;
        g57m_give_now(b->device, &n->piece);
        free(n), n = next;
    }
}
