/* SPDX-License-Identifier: MIT */
/* What the native driver writes for the GPU to read: descriptors, tables and jobs (docs/gpu-driver-design.md, "From Metal to jobs").
 *
 * It knows neither Metal nor a kernel. Whoever calls it brings the memory and hands the finished chain to the GPU. Nothing in here is
 * shared between threads: a pool and a chain belong to one encoder. */
#pragma once
#include "mali_compile.h"

struct mali_ptr { uint64_t gpu; void *cpu; };

/* Hands out memory piece by piece. 'more' gives a new block of at least 'size' bytes, aligned to 4096; no memory: gpu = 0 */
struct mali_pool {
    struct mali_ptr (*more)(void *context, uint32_t size, uint32_t *got);
    void *context;
    struct mali_ptr at;
    uint32_t left;
};
struct mali_ptr mali_take(struct mali_pool *pool, uint32_t size, uint32_t align);

/* As the GPU's registers say it */
struct mali_gpu {
    uint32_t cores, core_range; /* how many, and the highest number + 1 */
    uint32_t threads, group_threads, registers, tasks; /* a core's threads, the most in a group, a core's registers and tasks */
    uint32_t stacks; /* a core's */
    uint32_t tiler_levels;
    uint64_t sample_positions; /* memory with what pan_upload_sample_positions writes */
};

/* The tables of all textures and samplers of a device. A handle is a place in them */
struct mali_tables {
    uint64_t gpu; /* what a job gets */
    struct mali_ptr texture, sampler;
    uint32_t textures, samplers;
};
/* 'texture' and 'sampler' have 32 bytes for each entry and are zero */
bool mali_tables_make(struct mali_tables *t, struct mali_pool *pool, struct mali_ptr texture, uint32_t textures, struct mali_ptr sampler, uint32_t samplers);

struct mali_texture {
    uint32_t format; /* enum pipe_format */
    uint8_t dimension; /* enum mali_texture_dimension */
    bool tiled;
    uint32_t width, height, depth, layers /* 6 for a cube */, levels, samples;
    uint32_t row_bytes; /* 0: as is best. Only linear ones with one level */
};
struct mali_place { uint64_t offset, layer_bytes; uint32_t row_bytes; }; /* a level. With tiles, row_bytes is a row of them */
/* Where the levels are. The size of it all, or 0: the hardware can't */
uint64_t mali_texture_layout(const struct mali_texture *t, struct mali_place level[16]);
/* Writes the 1 + levels entries from 'index' on. 0: no memory, or no room in the table */
uint32_t mali_texture_describe(const struct mali_tables *tables, struct mali_pool *pool, const struct mali_texture *t, uint64_t pixels, uint32_t index);

/* With Metal's numbers for what they are */
struct mali_sampler {
    uint8_t min_linear, mag_linear, mip, address[3], border, compare, normalized, anisotropy;
    float lod_min, lod_max;
};
struct mali_sampler mali_sampler_inline(uint64_t bits); /* one that is written in the shader (mf_air_info) */
uint32_t mali_sampler_describe(const struct mali_tables *tables, const struct mali_sampler *s, uint32_t index);

/* A function that the GPU can run */
struct mali_program {
    const struct mali_function *function;
    uint64_t descriptor; /* 0: it does nothing */
    uint64_t plain, varying; /* a vertex function's other parts: positions without a point size, and what goes to the fragment function (or 0) */
};
bool mali_program_make(struct mali_program *p, const struct mali_function *f, struct mali_pool *code, struct mali_pool *descriptors);

struct mali_stacks { uint64_t gpu; uint32_t bytes; /* a thread */ };
uint64_t mali_stacks_size(const struct mali_gpu *gpu, uint32_t bytes);

struct mali_chain {
    const struct mali_gpu *gpu;
    struct mali_pool *pool, *local; /* 'local' is for threadgroup memory: the CPU never touches it */
    struct mali_stacks stacks;
    uint64_t first;
    uint32_t *last;
    unsigned jobs;
};
struct mali_dispatch {
    const struct mali_program *program;
    const struct mali_tables *tables;
    uint32_t *words; /* the table of enum mali_word. MORE is filled in here, the rest has to be there */
    uint32_t groups[3];
    unsigned after[2]; /* the jobs that have to be done before; 0: none */
    bool fills_next; /* it writes into the job that comes next in the chain. Otherwise the GPU may have read that one already */
};
/* The number of the job, 0 if there is no memory, and MALI_NOTHING if there is nothing to do */
enum { MALI_NOTHING = ~0u };
unsigned mali_dispatch(struct mali_chain *chain, const struct mali_dispatch *d);
/* The size of a dispatch, for shaders that ask. 'group': as Metal has it. 'grid': threads, or NULL for full groups */
void mali_words_grid(uint32_t *words, const uint32_t groups[3], const uint32_t group[3], const uint32_t *grid);

/* ---- drawing (mali_draw.c) ---- */

struct mali_target {
    struct mali_texture texture;
    uint64_t pixels; /* 0: no target with this number */
    uint32_t level, layer;
    bool clear, store; /* what was there before is not loaded yet: without 'clear' it is undefined */
    float color[4];
};
/* A render pass of one layer: draws in a chain, then a job that shades the pixels, alone in a chain of its own */
struct mali_pass {
    uint32_t width, height, targets;
    struct mali_target target[8];
    uint64_t heap, heap_size; /* for the tiler. Only one pass at a time may use it */
    uint64_t tiler;
};
enum mali_index { MALI_NO_INDEX, MALI_INDEX_16, MALI_INDEX_32 };
struct mali_draw {
    const struct mali_program *vertex, *fragment;
    const struct mali_tables *tables;
    uint32_t *vertex_words, *fragment_words; /* as in a dispatch. The system values for the vertices are filled in here */
    uint8_t mode; /* enum mesa_prim */
    enum mali_index index;
    uint64_t indices;
    uint32_t count, first, instances, first_instance; /* 'first': vertex, or what is added to each index */
    float viewport[6]; /* x, y, width, height, near, far, as in Metal */
    uint32_t scissor[4]; /* x, y, width, height */
    bool cull_front, cull_back, front_counterclockwise;
    unsigned after[2];
};
bool mali_pass_begin(struct mali_chain *chain, struct mali_pass *pass);
unsigned mali_draw(struct mali_chain *chain, struct mali_pass *pass, const struct mali_draw *d); /* as mali_dispatch */
uint64_t mali_pass_end(struct mali_chain *chain, struct mali_pass *pass); /* the second chain, or 0: no memory */
