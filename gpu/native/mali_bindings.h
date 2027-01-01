/* SPDX-License-Identifier: MIT */
/* How a function of the native driver finds what is bound to it (docs/gpu-driver-design.md, "Bindings").
 *
 * Everything that is bound has a place in one table of 32-bit words, the same for all functions (enum mali_word): 64-bit addresses
 * of buffers, and handles of textures and samplers as the hardware takes them (table << 24 | index). A function uses a few of
 * them. mali_bindings_finish gives those the registers that the GPU loads before the threads start (FAU, 128 words), and
 * writes down which word goes where. What has no room lies in a block of memory, whose address is in one of these registers. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct nir_shader;
struct nir_builder;
struct nir_def;

#define MALI_HANDLE(table, index) ((uint32_t)(table) << 24 | (index))
enum { MALI_TABLE_TEXTURE, MALI_TABLE_SAMPLER, MALI_TABLE_ATTRIBUTE, MALI_TABLE_VERTEX_BUFFER };
/* A texture that shaders write has 1 + its levels entries: the one to sample, then one to write for each level.
 * The first MALI_EMPTY_TEXTURES entries stay empty, so that a write to level n of nil finds nothing either. */
enum { MALI_EMPTY_TEXTURES = 32 };
/* Reads as 0, and what is written there is dropped */
#define MALI_NULL_ADDRESS (UINT64_C(1) << 63)

enum mali_word {
    MALI_WORD_BUFFER = 0,     /* 2 for each of 31 */
    MALI_WORD_MORE = 62,      /* 2: the address of the words without a register */
    MALI_WORD_TEXTURE = 64,   /* 128 */
    MALI_WORD_SAMPLER = 192,  /* 32, the function's own (MF_AIR_INLINE_SAMPLER_BASE) included */
    MALI_WORD_SYSTEM = 224,   /* 4 for each enum mali_system */
    MALI_WORD_THREADGROUP = 448, /* 32: where each [[threadgroup(n)]] argument begins in the group's memory, in bytes. The function's own variables lie before them */
    MALI_WORD_PARAMETER = 512, /* the translator's parameter block (MF_AIR_*_PARAM_OFF) */
    MALI_WORDS = 2048,
};
/* Of a draw with indices nobody knows which vertices it has. But none is that far behind the first: these are the up to three before it that the GPU runs, too */
#define MALI_ALL_VERTICES 0xfffffffcu
enum mali_system {
    MALI_SYSTEM_BLEND_CONSTANT,
    MALI_SYSTEM_VERTEX,    /* 0, first vertex, first instance, draw */
    MALI_SYSTEM_VERTICES,  /* how many, MALI_ALL_VERTICES with indices */
    MALI_SYSTEM_GROUPS,    /* 3 */
    MALI_SYSTEM_SAMPLES,   /* the address of the samples' positions (2), whether there are several */
    MALI_SYSTEM_VIEWPORT_SCALE,
    MALI_SYSTEM_VIEWPORT_OFFSET,
    MALI_SYSTEM_CONVERSION_16, /* for each of 8 targets, to write one with 16-bit values... */
    MALI_SYSTEM_CONVERSION_32 = MALI_SYSTEM_CONVERSION_16 + 2, /* ... and with 32-bit ones */
    MALI_SYSTEM_GROUP_SIZE = MALI_SYSTEM_CONVERSION_32 + 2, /* of a dispatch: threads of a group in x, y and z, and all together */
    MALI_SYSTEM_TEXELS, /* the address (2) of struct mali_tables' texels */
    MALI_SYSTEM_WHOLE_GROUP, /* of a dispatch: x, y, z as the program gave it. GROUP_SIZE is the size in this job, smaller at the edges of an uneven grid */
    MALI_SYSTEM_FIRST_GROUP, /* of a dispatch: x, y, z of this job's first group in the whole grid. 0 unless the grid is uneven */
    MALI_SYSTEM_STAGE_ORIGIN, /* of a dispatch: the address (2) of x, y, z, which count from there for the stage input. MALI_NULL_ADDRESS: 0 */
    MALI_SYSTEM_DRAWN, /* of a draw with indices whose vertex function writes: struct mali_drawn's table (2) and shift, whether there is one */
    MALI_SYSTEMS,
};

enum { MALI_REGISTER_WORDS = 128 };
struct mali_bindings {
    uint16_t registers, more;                   /* words */
    uint16_t in_register[MALI_REGISTER_WORDS];  /* enum mali_word, or MALI_WORDS for a gap */
    uint16_t in_memory[512];
};

/* Of the vertex function that 'b' writes: struct mali_drawn's table, its shift, and whether there is one */
#define MALI_DRAWN_FACTOR 0x9e3779b1u /* times the index, >> shift */
void mali_bindings_drawn(struct nir_builder *b, struct nir_def *v[3]);

/* Before mali_air_prepare_nir: slots become words of the table, and handles that threads may not agree on get a loop */
bool mali_bindings_lower(struct nir_shader *nir, struct mali_bindings *out, char *err, size_t err_size);
/* Between pan_preprocess_nir and pan_postprocess_nir */
void mali_bindings_lower_late(struct nir_shader *nir);
/* Between pan_postprocess_nir and pan_shader_compile, whose fau.reserved is then out->registers */
bool mali_bindings_finish(struct nir_shader *nir, struct mali_bindings *out, char *err, size_t err_size);

/* What the CPU does for a draw or a dispatch */
static inline void mali_bindings_fill(const struct mali_bindings *b, const uint32_t table[MALI_WORDS + 1], uint32_t *registers, uint32_t *more) {
    for (unsigned i = 0; i < b->registers; i++) registers[i] = table[b->in_register[i]];
    for (unsigned i = 0; i < b->more; i++) more[i] = table[b->in_memory[i]];
}
