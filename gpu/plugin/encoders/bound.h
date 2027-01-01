/* SPDX-License-Identifier: MIT */
/* What is bound for one kind of function: the words that it finds it by, and the resources behind them. Numbers come from a program: what is beyond the last place, or
 * an offset beyond the end of a buffer, binds nothing. */
#pragma once
#include "encoder.h"

enum { G57E_BUFFERS = 31, G57E_TEXTURES = 128, G57E_SAMPLERS = 16 };
struct g57e_bound {
    uint32_t words[MALI_WORDS + 1];
    uint32_t size[G57E_BUFFERS];      /* bytes from the address on, for attributes */
    struct g57m_resource *buffer[G57E_BUFFERS];
    uint64_t named[G57E_BUFFERS];     /* the lowest offset that g57e_use knows */
    struct g57m_texture *texture[G57E_TEXTURES];
    uint32_t new_buffers;             /* places that g57e_use hasn't been told of as they are now */
    uint64_t new_textures[2];
};
void g57e_bound_init(struct g57e_bound *b);
void g57e_bind_buffer(struct g57e_encoder *e, struct g57e_bound *b, uint64_t index, struct g57m_resource *r, uint64_t offset);
void g57e_bind_offset(struct g57e_bound *b, uint64_t index, uint64_t offset);
void g57e_bind_bytes(struct g57e_encoder *e, struct g57e_bound *b, uint64_t index, const void *bytes, uint64_t size);
/* Where the region of a kernel's stage input begins: three numbers, or their place in a buffer. Both NULL: at 0 */
void g57e_bind_origin(struct g57e_encoder *e, struct g57e_bound *b, const uint32_t origin[3], struct g57m_resource *r, uint64_t offset);
void g57e_bind_texture(struct g57e_encoder *e, struct g57e_bound *b, uint64_t index, struct g57m_texture *t);
void g57e_bind_sampler(struct g57e_encoder *e, struct g57e_bound *b, uint64_t index, struct g57m_sampler *s);
/* The limits take the place of the sampler's own, also where they are wider */
void g57e_bind_sampler_clamped(struct g57e_encoder *e, struct g57e_bound *b, uint64_t index, struct g57m_sampler *s, float lod_min, float lod_max);
/* Another function has the bindings now. NULL: there was none */
void g57e_bound_function(struct g57e_bound *b, const struct g57m_slots *before, const struct g57m_slots *now);
/* Before a job: names what it can reach and isn't named yet */
void g57e_bound_use(struct g57e_encoder *e, struct g57e_bound *b, const struct g57m_slots *s);
