/* SPDX-License-Identifier: MIT */
/* Fills, copies and mipmaps by compute jobs. Knows neither Metal nor a kernel.
 *
 * Copies take and give texels as plain memory: a kernel works out itself where each one is, in rows or in tiles. So no format is ever converted, and depth,
 * stencil, compressed blocks and samples are like all others. Only mipmaps read through a descriptor, which decodes their format.
 *
 * Jobs of one chain run side by side, unless they touch the same bytes and one of them writes: then there is a barrier before the later one. */
#pragma once
#include "mali_recorder.h"

/* Memory from 'gpu' on. 'same': a number for its first byte, equal for the same byte under whichever address (surfaces can have several) */
struct mali_blit_memory { uint64_t gpu, same, bytes; };

/* One side of a copy of texels: a level of a texture, or rows in a buffer */
struct mali_blit_side {
    struct mali_blit_memory memory;
    const struct mali_texture *texture; /* NULL: rows, in the format of the other side */
    uint32_t level, origin[3];          /* of a texture. In pixels; the third is a slice of a 3D texture, or a layer */
    uint64_t row_bytes, image_bytes;    /* of rows. Not needed for one row or one image */
};

/* Everything that makes one kernel different from another. All bytes count, as it is a key */
enum mali_blit_what { MALI_BLIT_FILL, MALI_BLIT_BYTES, MALI_BLIT_TEXELS, MALI_BLIT_MIPMAP };
struct mali_blit_kernel {
    uint8_t what;
    uint8_t bytes;               /* of a texel or block */
    uint8_t to_tile, from_tile;  /* log2 of a tile's texels along a side, 0: rows */
    uint8_t to_align, from_align; /* that the addresses are sure to have */
    uint8_t taps[3], volume;     /* of a mipmap: texels that one is made of, along each axis; whether it is a 3D texture */
    uint8_t zero[2];
    uint32_t format;             /* of a mipmap: enum pipe_format */
};
struct nir_shader;
struct nir_shader *mali_blit_nir(const void *kernel); /* a struct mali_blit_kernel. Reads the words of buffers 0 to 6 and of texture 0 */
/* Threads of its groups. They are fixed */
void mali_blit_group(const struct mali_blit_kernel *k, uint32_t group[3]);

struct mali_blit_touch { uint64_t from, to, start, layer_bytes; uint32_t row_bytes, low[2], high[2]; uint8_t bytes, tile; bool writes; };
enum { MALI_BLIT_TOUCHES = 128 };
struct mali_blit {
    struct mali_recorder *recorder; /* its jobs don't wait for one another by themselves ('concurrent') */
    const struct mali_tables *tables;
    void *context;
    /* NULL: no memory */
    const struct mali_program *(*kernel)(void *context, const struct mali_blit_kernel *k);
    /* A handle to sample with, which stays until the jobs have run. 0: no memory */
    uint32_t (*view)(void *context, const struct mali_texture *t, const struct mali_view *v, uint64_t pixels);
    uint64_t sampled[2];            /* from where to where this chain has read through descriptors */
    unsigned touches;               /* since the last barrier */
    struct mali_blit_touch touch[MALI_BLIT_TOUCHES];
};
enum mali_blit_result {
    MALI_BLIT_OK,
    MALI_BLIT_FULL,    /* go on with a new chain that waits for this one: mali_blit_next(), and the same call again */
    MALI_BLIT_INVALID, /* outside of a texture or buffer, or formats that don't fit. Nothing was written */
    MALI_BLIT_FAILED,  /* no memory */
};
void mali_blit_next(struct mali_blit *b, struct mali_recorder *recorder); /* the first chain, too */
enum mali_blit_result mali_blit_fill(struct mali_blit *b, const struct mali_blit_memory *to, uint8_t value);
enum mali_blit_result mali_blit_bytes(struct mali_blit *b, const struct mali_blit_memory *to, const struct mali_blit_memory *from); /* as many as 'to' has */
/* 'size' in pixels, for both calls; up to the end of a level it need not be a multiple of a block. With 4 samples both sides are textures */
/* The bytes that it can touch of a side whose other one is 'other', from the beginning of its memory: of a texture, whole layers of the level. False: none that it has */
bool mali_blit_reach(const struct mali_blit_side *s, const struct mali_texture *other, const uint32_t size[3], uint64_t *from, uint64_t *bytes);
enum mali_blit_result mali_blit_texels(struct mali_blit *b, const struct mali_blit_side *to, const struct mali_blit_side *from, const uint32_t size[3]);
/* All levels of 'v' from its first one. Texels are averaged as linear values, each weighted by how much of it the smaller one covers */
enum mali_blit_result mali_blit_mipmaps(struct mali_blit *b, const struct mali_blit_memory *memory, const struct mali_texture *t, const struct mali_view *v);
