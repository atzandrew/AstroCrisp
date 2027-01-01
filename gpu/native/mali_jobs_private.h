/* SPDX-License-Identifier: MIT */
/* What mali_jobs.c and mali_draw.c share */
#pragma once
#define PAN_ARCH 9
#include "mali_jobs.h"

#include "genxml/gen_macros.h"
#include "pan_desc.h"
#include "pan_image.h"

struct mali_image {
    struct pan_image image;
    struct pan_image_plane plane;
};
bool mali_image_make(const struct mali_texture *t, uint64_t pixels, struct mali_image *i);
/* A view of one level and layer */
bool mali_image_view(const struct mali_texture *t, uint64_t pixels, unsigned level, unsigned layer, struct mali_image *i, struct pan_image_view *view);
/* The whole environment of a shader. 'writes': the GPU may change its registers. False: no memory */
bool mali_environment(struct mali_chain *c, struct MALI_SHADER_ENVIRONMENT *e, const struct mali_function *f, uint64_t descriptor, const struct mali_tables *tables,
                      uint32_t *words, const struct mali_local *local, bool writes);
/* The job of a dispatch. 'indirect': it has no type, no size and registers that can be written, until the job before it has filled them in */
struct mali_compute_job { struct mali_ptr job; uint64_t registers; };
unsigned mali_dispatch_job(struct mali_chain *chain, const struct mali_dispatch *d, bool indirect, struct mali_compute_job *to);
/* How many groups a task may have for the registers and threads of a core */
uint32_t mali_task_fit(const struct mali_gpu *gpu, const struct mali_function *f, uint32_t threads);
/* Only the part of it for stacks; for functions without threadgroup memory */
uint64_t mali_storage(struct mali_chain *c, const struct mali_function *f);
/* Puts the job at the end of the chain. It starts when those it waits for are done, whatever their order in the chain. 'number' and 'fills_next': as in a dispatch */
void mali_add(struct mali_chain *c, struct mali_ptr job, enum mali_job_type type, unsigned number, const unsigned after[2], bool fills_next);

/* What mali_helper_dispatch gets in slot 0 */
struct mali_fill_dispatch {
    uint64_t arguments, job, registers; /* three words; what they go into */
    uint32_t header, nothing;           /* the word of the header with the type: as a dispatch, and if there are no groups */
    uint32_t fit, cores, group[3];      /* for the cut into tasks, and for the grid's threads */
    uint32_t place[6];                  /* the registers with the grid's groups and threads, or ~0 */
};
/* What mali_helper_draw gets for each draw */
struct mali_fill_draw {
    uint64_t arguments, job, registers;
    uint64_t indices, instanced; /* the index buffer; a list of struct mali_fill_buffer */
    uint32_t header, nothing;
    uint32_t index_shift;        /* log2 of an index's bytes, or 0: no indices */
    uint32_t buffers;            /* in that list */
    uint32_t place[3];           /* the registers with the first vertex, the first instance and the count, or ~0 */
    uint32_t zero;
};
/* A vertex buffer that goes by instances. The hardware counts them from 0 */
struct mali_fill_buffer { uint64_t descriptor, address; uint32_t bytes, stride; };
/* What mali_helper_edges gets */
enum { MALI_EDGE_BLOCK = 48 /* indices */, MALI_MOST_EDGE_VERTICES = 1 << 20 /* of an indirect draw without indices: nobody knows how many it has */ };
struct mali_fill_edges {
    struct mali_fill_draw draw;  /* for MALI_EDGES_INDIRECT */
    uint64_t from, to, restarts; /* indices; a word for each block: the place after the last restart, or 0 */
    uint32_t bits;               /* of an index: 0, 16, 32 */
    uint32_t strip, count, most; /* 'most': indices, or vertices, that there is room for */
};
/* The G57 also runs vertices next to those that a draw has (mali_compile.c). Where the vertex function writes, it looks itself up in this table. A place of the
 * table has an index + 1, or 0, and an index is at the first place from MALI_DRAWN_PLACE on that was free */
struct mali_drawn {
    uint64_t from, table, arguments; /* the indices; Metal's words of an indirect draw, or 0 */
    uint32_t bits, indexed;          /* of an index: 0, 16, 32; whether 'arguments' has five words */
    uint32_t count, shift;           /* indices, or the most there can be; the table has 1 << (32 - shift) places */
};
#define MALI_TAKE(pool, T) mali_take(pool, pan_size(T), pan_alignment(T))
