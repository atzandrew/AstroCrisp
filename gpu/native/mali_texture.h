/* SPDX-License-Identifier: MIT */
/* Memory in pieces, and textures, samplers and their tables as the GPU reads them (docs/gpu-driver-design.md, "From Metal to jobs"). Without Mesa's
 * headers, so that the Metal plug-in can include it, too. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

struct mali_ptr { uint64_t gpu; void *cpu; };

/* Hands out memory piece by piece. 'more' gives a new block of at least 'size' bytes, aligned to 4096; no memory: gpu = 0 */
struct mali_pool {
    struct mali_ptr (*more)(void *context, uint32_t size, uint32_t *got);
    void *context;
    struct mali_ptr at;
    uint32_t left;
};
struct mali_ptr mali_take(struct mali_pool *pool, uint32_t size, uint32_t align);

/* The tables of all textures and samplers of a device. A handle is a place in them */
struct mali_tables {
    uint64_t gpu; /* what a job gets */
    struct mali_ptr texture, sampler;
    uint32_t textures, samplers;
    uint64_t texels; /* a word for each texture: how many texels a texture buffer has, which its 2D entry can't say. 0: there are none */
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

/* ---- views, for a table whose pages have addresses of their own ---- */

/* What a texture object of Metal shows of a texture */
struct mali_view {
    uint32_t format; /* enum pipe_format, with blocks as large as the texture's */
    uint8_t dimension; /* enum mali_texture_dimension */
    uint8_t swizzle[4]; /* enum pipe_swizzle. Only for sampling: writing takes the channels as they are */
    uint32_t first_level, levels, first_layer, layers; /* layers: 6 for each cube */
    float min_lod;
    uint32_t texels; /* of a texture buffer, whose texture is 2D and 4096 wide. 0: it is none */
};
enum { MALI_ENTRY = 32, MALI_BUFFER_WIDTH = 4096 };
/* Bytes for the parts that the entries point to, aligned to 64. 0: the hardware can't */
uint32_t mali_view_size(const struct mali_texture *t, const struct mali_view *v, bool writes);
/* 'entry' has room for 1 + (writes ? v->levels : 0) entries: one to sample, then one for each level to write */
bool mali_view_describe(const struct mali_texture *t, const struct mali_view *v, bool writes, uint64_t pixels, struct mali_ptr parts, void *entry);
/* A sampler's entry, wherever it lies */
void mali_sampler_entry(const struct mali_sampler *s, void *entry);

/* Between a program's rows and a texture that the CPU can reach, one level and layer (of 3D: slice). 'pixels' is where the whole texture begins; x, y, width, height in pixels, multiples of a block */
struct mali_cpu_copy { uint32_t level, layer, x, y, width, height, row_bytes; void *rows; void *pixels; };
void mali_texture_read(const struct mali_texture *t, const struct mali_cpu_copy *c);
void mali_texture_write(const struct mali_texture *t, const struct mali_cpu_copy *c);

/* ---- formats (mali_formats.c) ---- */

enum mali_can {
    MALI_CAN_SAMPLE = 1, MALI_CAN_FILTER = 2, MALI_CAN_WRITE = 4 /* from a shader */, MALI_CAN_TARGET = 8, MALI_CAN_BLEND = 16, MALI_CAN_SAMPLES = 32 /* 4 of them */,
    MALI_CAN_RESOLVE = 64, MALI_CAN_BUFFER = 128 /* as a texture buffer */, MALI_CAN_READ_WRITE = 256 /* both in one shader */, MALI_CAN_ATOMIC = 512,
};
struct mali_format_info {
    uint32_t pipe, stencil;   /* enum pipe_format; of a second plane, or 0 */
    uint32_t write;           /* what a shader writes it as, if that is something else (A8 is written as R8) */
    uint32_t raw;             /* unsigned integers of the same size, for copies. 0: compressed, copied by address */
    uint32_t can;             /* enum mali_can */
    uint8_t block_bytes, block_width, block_height, swizzle[4];
    bool srgb, depth, compressed;
};
/* 'metal' is MTLPixelFormat. NULL: not offered */
const struct mali_format_info *mali_format_of(uint32_t metal);
/* MTLVertexFormat to enum pipe_format. 0: not offered */
uint32_t mali_vertex_format(uint32_t metal);
