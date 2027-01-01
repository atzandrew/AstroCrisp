/* SPDX-License-Identifier: MIT */
/* What the native driver writes for the GPU to read: descriptors, tables and jobs (docs/gpu-driver-design.md, "From Metal to jobs").
 *
 * It knows neither Metal nor a kernel. Whoever calls it brings the memory and hands the finished chain to the GPU. Nothing in here is
 * shared between threads: a pool and a chain belong to one encoder. */
#pragma once
#include "mali_compile.h"
#include "mali_texture.h"
#include "pan_earlyzs.h"
#include <pthread.h>

/* Memory that the GPU reads and writes, memory that it only reads, and code are mapped differently, so each has pools of its own */

/* As the GPU's registers say it */
struct mali_gpu {
    uint32_t cores, core_range; /* how many, and the highest number + 1 */
    uint32_t threads, group_threads, registers, tasks; /* a core's threads, the most in a group, a core's registers and tasks */
    uint32_t stacks; /* a core's */
    uint32_t tiler_levels;
    uint64_t sample_positions; /* memory with what pan_upload_sample_positions writes */
};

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

/* So many jobs, and the recorder begins another unit or another part of the pass. What the hardware's job manager can really do is not known: no number of its own
 * ends here, since jobs that nothing waits for need none */
enum { MALI_CHAIN_JOBS = 1 << 18 };
struct mali_chain {
    const struct mali_gpu *gpu;
    struct mali_pool *pool;        /* what the GPU writes: the jobs, which have its progress in their headers, and the tiler's descriptors */
    struct mali_pool *descriptors; /* all that it only reads */
    struct mali_pool *local;       /* for threadgroup memory: the CPU never touches it */
    struct mali_stacks stacks;
    struct mali_frame_shaders *frame; /* for passes */
    uint64_t first;
    uint32_t *last;
    uint32_t jobs;
    uint64_t storage[2]; /* forgotten when 'stacks' changes: what functions without threadgroup memory have: without and with a stack */
};
/* Threadgroup memory: every core has room for 'instances' groups at a time, and the others wait. 'instances' and the bytes of one are powers of two */
struct mali_local { uint64_t gpu; uint32_t bytes, instances; };
/* For groups of 'threads' threads that need 'bytes' each, if 'parts' jobs of this kind share what one may have at most. 'groups': how many, NULL if nobody knows.
 * 'gpu' stays 0, and the result is the size of it all */
uint64_t mali_local_size(const struct mali_gpu *gpu, uint32_t bytes, uint32_t threads, const uint32_t *groups, unsigned parts, struct mali_local *l);

struct mali_dispatch {
    const struct mali_program *program;
    const struct mali_tables *tables;
    uint32_t *words; /* the table of enum mali_word. MORE and TEXELS are filled in here, the rest has to be there */
    uint32_t groups[3];
    uint32_t group[3]; /* threads in one, for a function that is made for any size. Others have their own */
    const struct mali_local *local; /* NULL: takes what the function itself needs */
    unsigned number;   /* of the job: no other in the chain has it. 0: nobody waits for this one */
    unsigned after[2]; /* the jobs that have to be done before; 0: none */
    bool fills_next;   /* it writes into the job that comes next in the chain. Otherwise the GPU may have read that one already */
};
/* What became of a job. Without work there is none, and nobody may wait for its number */
enum { MALI_NO_MEMORY, MALI_ADDED, MALI_NOTHING = ~0u };
unsigned mali_dispatch(struct mali_chain *chain, const struct mali_dispatch *d);
/* The size of a dispatch in one job, for shaders that ask. 'group': as Metal has it. 'grid': threads, or NULL for full groups */
void mali_words_grid(uint32_t *words, const uint32_t groups[3], const uint32_t group[3], const uint32_t *grid);

/* ---- jobs that fill in others (mali_helpers.c) ---- */

/* The driver's own kernel for an indirect dispatch: NIR with its one buffer in slot 0, for mali_bindings_lower and mali_finish. 'parameter' is not used */
struct nir_shader *mali_helper_dispatch(const void *parameter);
/* One thread for each indirect draw. They can be far behind this job */
struct nir_shader *mali_helper_draw(const void *parameter);
/* Triangles as lines: indices for their edges. 'parameter': an enum mali_edges */
enum mali_edges {
    MALI_EDGES_SIMPLE,   /* strips, and triangles without indices: each thread has a triangle */
    MALI_EDGES_RESTARTS, /* lists with indices, where a restart moves all triangles behind it: the last restart of each block, */
    MALI_EDGES_BEFORE,   /* the last one before each block, by one thread, */
    MALI_EDGES_LIST,     /* and the triangles */
    MALI_EDGES_INDIRECT, /* everything by one thread, which also fills in the draw */
    MALI_DRAWN_CLEAR,    /* and something else that is made of indices: the table of the vertices that a draw has (struct mali_drawn) */
    MALI_DRAWN_MARK,
    MALI_EDGES,
};
struct nir_shader *mali_helper_edges(const void *parameter);
/* Samples that passed: each core has counted for itself, and Metal has one number. A thread for each of these in slot 0 */
struct mali_sum { uint64_t from, to; uint32_t cores, count /* so many from here on have the same 'to'; 0: one before has done it */, add /* to what is there */, unused; };
struct nir_shader *mali_helper_sum(const void *parameter);
/* 16 bytes for each thread, as struct mali_copy in slot 0 says */
struct mali_copy { uint64_t from, to; };
struct nir_shader *mali_helper_copy(const void *parameter);

/* ---- drawing (mali_draw.c) ---- */

enum mali_step { MALI_STEP_VERTEX, MALI_STEP_INSTANCE, MALI_STEP_CONSTANT };
struct mali_attribute { enum pipe_format format; uint32_t offset; uint8_t buffer; }; /* format 0: there is none with this number */
struct mali_layout { uint32_t stride, rate; enum mali_step step; }; /* of a buffer with attributes. 'rate': instances that get the same value */
struct mali_pipeline_info {
    const struct mali_function *vertex, *fragment; /* of mali_compile_pair, with the same 'fixed' */
    const struct mali_fixed *fixed;
    struct mali_attribute attribute[31];
    struct mali_layout layout[31];
};
struct mali_pipeline {
    struct mali_program vertex, fragment;
    bool shades; /* the fragment function has something to do */
    uint32_t samples, written; /* 'written': targets, as bits */
    /* attributes come from 'buffers' buffers, whose numbers are in 'buffer' */
    uint64_t attribute;
    uint32_t attributes, buffers;
    uint8_t buffer[31];
    struct mali_layout layout[31];
    /* the targets' blending, and those of them that need the alpha of the colour constant */
    uint64_t blend;
    uint32_t blend_word[8][4], constant;
    enum pipe_format format[8];
    uint32_t conversion[2][8]; /* to read a target */
    struct pan_earlyzs_lut early;
    /* 'kills': makes pixels below superfluous. 'rotates': a triangle may start at any corner. 'reorders': the order of the triangles doesn't matter if depth decides */
    bool kills, alpha_to_coverage, rotates, reorders;
};
bool mali_pipeline_make(struct mali_pipeline *p, const struct mali_pipeline_info *info, struct mali_pool *code, struct mali_pool *descriptors);
/* For a pass that has other targets than the pipeline was made for. 'there': those it has, as bits. What would go to a missing one is dropped */
bool mali_pipeline_fit(struct mali_pipeline *p, uint32_t there, struct mali_pool *descriptors);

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
    bool cull_front, cull_back, front_counterclockwise, clamp_depth /* instead of clipping */, discard /* nothing is rasterized */;
    const struct mali_depth *depth; /* NULL: everything passes, and nothing is written. Must not change during a pass */
    uint8_t reference[2]; /* of the stencil, front and back */
    float bias, bias_slope, bias_clamp;
    float blend_constant[4];
    enum mali_count counts; /* samples that pass, added to the 8 bytes of each core at 'counter' */
    uint64_t counter;
    unsigned number, after[2]; /* as in a dispatch */
    /* only for mali_record_draw */
    uint64_t indirect; /* address of Metal's words for a draw, which replace count, first, instances and first_instance, and say where in 'indices' it begins. 0: none */
    uint32_t most;     /* indices that are there from 'indices' on, for 'indirect' with 'lines' or a vertex function that writes */
    bool lines;        /* triangles as their edges */
    const struct mali_program *helper, *const *edges; /* mali_helper_draw() for 'indirect'; MALI_EDGES programs for 'lines', and for indices with a vertex function that writes */
};

/* ---- render passes (mali_pass.c) ---- */

/* The small functions that load a target into the tiles and resolve it. They belong to the device: made when first needed, and kept */
struct mali_frame_shaders {
    pthread_mutex_t lock;
    struct mali_pool *code, *descriptors;
    struct mali_frame_shader *first;
};
void mali_frame_shaders_free(struct mali_frame_shaders *all); /* their memory in the pools stays */
enum mali_resolve { MALI_RESOLVE_AVERAGE /* of colours; for depth, stencil and integers sample 0 */, MALI_RESOLVE_MIN, MALI_RESOLVE_MAX };
struct mali_target {
    struct mali_texture texture;
    uint64_t pixels; /* 0: no target with this number. Any other number for one without memory, which is neither loaded nor stored */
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
enum { MALI_TILER_BYTES = 256 };
/* A render pass of one layer: draws in a chain, then a chain that shades the pixels */
struct mali_pass {
    uint32_t width, height, samples, targets;
    struct mali_target target[8], depth, stencil; /* depth and stencil are textures of their own */
    struct mali_heap heap; /* only one pass at a time may use it */
    uint64_t tiler;
    struct mali_ptr begun; /* what the tiler goes on from, MALI_TILER_BYTES. As it is now, another part of the pass can begin with it, too */
    /* What follows belongs to one encoder. Several that draw into the same pass have copies of the whole struct, made after mali_pass_begin */
    bool drawn;
    struct { struct mali_ptr job, list; uint32_t used, room; unsigned number, after; } filler; /* the job that fills in the indirect draws, for now */
    struct { /* of the last draw, for one with the same */
        struct mali_depth_key { const struct mali_depth *depth; float bias[3]; uint8_t reference[2], source, clamp; } key;
        uint64_t depth;
    } last;
};
bool mali_pass_begin(struct mali_chain *chain, struct mali_pass *pass);
/* x and y of each sample in a pixel, 0 to 1. 0: no memory */
unsigned mali_draw(struct mali_chain *chain, struct mali_pass *pass, const struct mali_draw *d); /* as mali_dispatch */
/* With numbers, barriers, 'indirect' and 'lines'. 'after' isn't used. False: 'full', also if the tiler's memory might not do, or 'failed' */
struct mali_recorder;
bool mali_record_draw(struct mali_recorder *r, struct mali_pass *pass, const struct mali_draw *d);
/* What the tiler may need for a draw, in bytes. Too much, rather */
uint64_t mali_draw_estimate(const struct mali_draw *d);
bool mali_pass_end(struct mali_chain *chain, struct mali_pass *pass, struct mali_work *work); /* false: no memory */
/* Ends a part of a pass: everything is stored, and the next part loads it, after mali_pass_begin with a new chain. All targets need memory for this */
bool mali_pass_cut(struct mali_chain *chain, struct mali_pass *pass, struct mali_work *work);
