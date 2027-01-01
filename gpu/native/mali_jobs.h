/* SPDX-License-Identifier: MIT */
/* What the native driver writes for the GPU to read: descriptors, tables and jobs (docs/gpu-driver-design.md, "From Metal to jobs").
 *
 * It knows neither Metal nor a kernel. Whoever calls it brings the memory and hands the finished chain to the GPU. Nothing in here is
 * shared between threads: a pool and a chain belong to one encoder. */
#pragma once
#include "mali_compile.h"
#include "pan_earlyzs.h"
#include <pthread.h>

struct mali_ptr { uint64_t gpu; void *cpu; };

/* Hands out memory piece by piece. 'more' gives a new block of at least 'size' bytes, aligned to 4096; no memory: gpu = 0 */
struct mali_pool {
    struct mali_ptr (*more)(void *context, uint32_t size, uint32_t *got);
    void *context;
    struct mali_ptr at;
    uint32_t left;
};
struct mali_ptr mali_take(struct mali_pool *pool, uint32_t size, uint32_t align);

/* Memory that the GPU reads and writes, memory that it only reads, and code are mapped differently, so each has pools of its own */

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
    uint32_t entry[2][4]; /* the first two tables, for those that need more */
};
/* 'texture' and 'sampler' have 32 bytes for each entry and are zero. The GPU only reads them and what comes from 'descriptors', here and below */
bool mali_tables_make(struct mali_tables *t, struct mali_pool *descriptors, struct mali_ptr texture, uint32_t textures, struct mali_ptr sampler, uint32_t samplers);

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
uint32_t mali_texture_describe(const struct mali_tables *tables, struct mali_pool *descriptors, const struct mali_texture *t, uint64_t pixels, uint32_t index);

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

/* Memory for the tiler. 'handle' is the kernel's name for it */
struct mali_heap { uint64_t gpu, size; uint32_t handle; };
/* What the kernel gets in one piece: a render pass, or a chain of compute jobs in 'first' */
struct mali_work {
    uint64_t first;        /* compute, vertices and tiler. 0: a pass without draws */
    uint64_t fragment;     /* then the jobs that shade the pixels: one, or a second one that resolves what the first has stored */
    struct mali_heap heap; /* the pass has it from the beginning of 'first' to the end of 'fragment'. All 0 without 'first' */
};

struct mali_chain {
    const struct mali_gpu *gpu;
    struct mali_pool *pool;        /* what the GPU writes: the jobs, which have its progress in their headers, and the tiler's descriptors */
    struct mali_pool *descriptors; /* all that it only reads */
    struct mali_pool *local;       /* for threadgroup memory: the CPU never touches it */
    struct mali_stacks stacks;
    struct mali_frame_shaders *frame; /* for passes */
    uint64_t first;
    uint32_t *last;
    unsigned jobs;
    uint64_t storage[2]; /* what functions without threadgroup memory have: without and with a stack */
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

enum mali_step { MALI_STEP_VERTEX, MALI_STEP_INSTANCE, MALI_STEP_CONSTANT };
struct mali_attribute { enum pipe_format format; uint32_t offset; uint8_t buffer; }; /* format 0: there is none with this number */
struct mali_layout { uint32_t stride, rate; enum mali_step step; }; /* of a buffer with attributes. 'rate': instances that get the same value */
struct mali_pipeline_info {
    const struct mali_function *vertex, *fragment; /* of mali_compile_pair, with the same 'fixed' */
    const struct mali_fixed *fixed;
    struct mali_attribute attribute[16];
    struct mali_layout layout[31];
};
struct mali_pipeline {
    struct mali_program vertex, fragment;
    bool shades; /* the fragment function has something to do */
    uint32_t samples, written; /* 'written': targets, as bits */
    /* attributes come from 'buffers' buffers, whose numbers are in 'buffer' */
    uint64_t attribute;
    uint32_t attributes, buffers;
    uint8_t buffer[16];
    struct mali_layout layout[16];
    /* the targets' blending, and those of them that need the alpha of the colour constant */
    uint64_t blend;
    uint32_t blend_word[8][4], constant;
    enum pipe_format format[8];
    uint32_t conversion[2][8]; /* to read a target */
    struct pan_earlyzs_lut early;
    bool kills, alpha_to_coverage, rotates; /* 'kills': makes pixels below superfluous. 'rotates': a triangle may start at any corner */
};
bool mali_pipeline_make(struct mali_pipeline *p, const struct mali_pipeline_info *info, struct mali_pool *code, struct mali_pool *descriptors);

/* Numbers for comparing and for what happens to a stencil are Metal's. {0} is not the default: 'compare' is then "never" */
struct mali_stencil { uint8_t compare, fail, depth_fail, pass, read, write; };
struct mali_depth {
    uint8_t compare;
    bool write, stencil;
    struct mali_stencil front, back;
};

enum mali_index { MALI_NO_INDEX, MALI_INDEX_16, MALI_INDEX_32 };
enum mali_count { MALI_COUNT_NOTHING, MALI_COUNT_ANY, MALI_COUNT_SAMPLES };
struct mali_draw {
    const struct mali_pipeline *pipeline;
    const struct mali_tables *tables;
    uint32_t *vertex_words, *fragment_words; /* as in a dispatch. The system values of a draw are filled in here */
    const uint32_t *vertex_size; /* bytes that each of the 31 buffers has from its address on, for attributes. NULL: enough */
    uint8_t mode; /* enum mesa_prim */
    enum mali_index index;
    uint64_t indices;
    uint32_t count, first, instances, first_instance; /* 'first': vertex, or what is added to each index */
    float viewport[6]; /* x, y, width, height, near, far, as in Metal */
    uint32_t scissor[4]; /* x, y, width, height */
    bool cull_front, cull_back, front_counterclockwise, clamp_depth /* instead of clipping */;
    const struct mali_depth *depth; /* NULL: everything passes, and nothing is written. Must not change during a pass */
    uint8_t reference[2]; /* of the stencil, front and back */
    float bias, bias_slope, bias_clamp;
    float blend_constant[4];
    enum mali_count counts; /* samples that pass, added to the 8 bytes of each core at 'counter' */
    uint64_t counter;
    unsigned after[2];
};

/* ---- render passes (mali_pass.c) ---- */

/* The small functions that load a target into the tiles and resolve it. They belong to the device: made when first needed, and kept */
struct mali_frame_shaders {
    pthread_mutex_t lock;
    struct mali_pool *code, *descriptors;
    struct mali_frame_shader *first;
};
enum mali_resolve { MALI_RESOLVE_AVERAGE /* of colours; for depth, stencil and integers sample 0 */, MALI_RESOLVE_MIN, MALI_RESOLVE_MAX };
struct mali_target {
    struct mali_texture texture;
    uint64_t pixels; /* 0: no target with this number */
    uint32_t level, layer;
    bool load, clear, store; /* neither load nor clear: undefined at the start */
    float color[4]; /* the depth is the first */
    uint8_t stencil;
    /* where one sample goes that is made of all, or nothing at 'resolved' */
    struct mali_texture resolve_texture;
    uint64_t resolved;
    uint32_t resolve_level, resolve_layer;
    enum mali_resolve resolve;
};
/* A render pass of one layer: draws in a chain, then a chain that shades the pixels */
struct mali_pass {
    uint32_t width, height, samples, targets;
    struct mali_target target[8], depth, stencil; /* depth and stencil are textures of their own */
    struct mali_heap heap; /* only one pass at a time may use it */
    uint64_t tiler;
    bool drawn;
    struct { /* of the last draw, for one with the same */
        struct mali_depth_key { const struct mali_depth *depth; float bias[3]; uint8_t reference[2], source, clamp; } key;
        uint64_t depth;
    } last;
};
bool mali_pass_begin(struct mali_chain *chain, struct mali_pass *pass);
unsigned mali_draw(struct mali_chain *chain, struct mali_pass *pass, const struct mali_draw *d); /* as mali_dispatch */
bool mali_pass_end(struct mali_chain *chain, struct mali_pass *pass, struct mali_work *work); /* false: no memory */
