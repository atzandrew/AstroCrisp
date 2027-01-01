/* SPDX-License-Identifier: MIT */
#include "bound.h"

#include <string.h>

static void address(struct g57e_bound *b, unsigned i, uint64_t gpu, uint64_t bytes) {
    memcpy(&b->words[MALI_WORD_BUFFER + 2 * i], &gpu, 8);
    b->size[i] = bytes < UINT32_MAX ? (uint32_t)bytes : UINT32_MAX;
}
static void keep(struct g57e_encoder *e, void *object) {
    if (!g57m_commands_bind(e->commands, object)) e->failed = true; /* the command buffer has noted why */
}

void g57e_bound_init(struct g57e_bound *b) {
    memset(b, 0, sizeof(*b));
    for (unsigned i = 0; i < G57E_BUFFERS; i++) address(b, i, MALI_NULL_ADDRESS, 0);
    g57e_bind_origin(NULL, b, NULL, NULL, 0);
}
static void place_buffer(struct g57e_bound *b, unsigned i, uint64_t offset) {
    const struct g57m_resource *const r = b->buffer[i];
    if (!r || offset > r->bytes) { address(b, i, MALI_NULL_ADDRESS, 0); return; }
    address(b, i, r->gpu + offset, r->bytes - offset);
    if (offset < b->named[i]) b->named[i] = offset, b->new_buffers |= 1u << i;
}
void g57e_bind_buffer(struct g57e_encoder *e, struct g57e_bound *b, uint64_t index, struct g57m_resource *r, uint64_t offset) {
    if (index >= G57E_BUFFERS) return;
    if (b->buffer[index] != r) {
        b->buffer[index] = r, b->named[index] = UINT64_MAX;
        if (r) keep(e, r);
    }
    place_buffer(b, (unsigned)index, offset);
}
void g57e_bind_offset(struct g57e_bound *b, uint64_t index, uint64_t offset) {
    if (index < G57E_BUFFERS && b->buffer[index]) place_buffer(b, (unsigned)index, offset);
}
void g57e_bind_bytes(struct g57e_encoder *e, struct g57e_bound *b, uint64_t index, const void *bytes, uint64_t size) {
    if (index >= G57E_BUFFERS) return;
    b->buffer[index] = NULL;
    const struct mali_ptr at = bytes && size && size <= UINT32_MAX / 2 && !e->failed ? mali_take(e->recorder.chain.descriptors, (uint32_t)size, 16) : (struct mali_ptr){0};
    if (at.gpu) memcpy(at.cpu, bytes, size);
    else if (bytes && size) g57e_fail(e, G57M_NO_MEMORY, "no memory to encode");
    address(b, (unsigned)index, at.gpu ? at.gpu : MALI_NULL_ADDRESS, at.gpu ? size : 0);
}
void g57e_bind_origin(struct g57e_encoder *e, struct g57e_bound *b, const uint32_t origin[3], struct g57m_resource *r, uint64_t offset) {
    uint64_t at = MALI_NULL_ADDRESS;
    if (r) {
        keep(e, r), g57e_use(e, r, G57_READS, offset, 12, false), at = r->gpu + offset;
    } else if (origin && (origin[0] || origin[1] || origin[2]) && !e->failed) {
        const struct mali_ptr p = mali_take(e->recorder.chain.descriptors, 12, 16);
        if (p.gpu) memcpy(p.cpu, origin, 12), at = p.gpu;
        else g57e_fail(e, G57M_NO_MEMORY, "no memory to encode");
    }
    memcpy(&b->words[MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_STAGE_ORIGIN], &at, 8);
}
void g57e_bind_texture(struct g57e_encoder *e, struct g57e_bound *b, uint64_t index, struct g57m_texture *t) {
    if (index >= G57E_TEXTURES || b->texture[index] == t) return;
    b->texture[index] = t, b->words[MALI_WORD_TEXTURE + index] = t ? t->handle : 0;
    if (!t) return;
    keep(e, t);
    b->new_textures[index / 64] |= UINT64_C(1) << index % 64;
}
void g57e_bind_sampler(struct g57e_encoder *e, struct g57e_bound *b, uint64_t index, struct g57m_sampler *s) {
    if (index >= G57E_SAMPLERS) return;
    b->words[MALI_WORD_SAMPLER + index] = s ? s->handle : 0;
    if (s) keep(e, s);
}
void g57e_bind_sampler_clamped(struct g57e_encoder *e, struct g57e_bound *b, uint64_t index, struct g57m_sampler *s, float lod_min, float lod_max) {
    if (index >= G57E_SAMPLERS) return;
    g57e_bind_sampler(e, b, index, s);
    if (!s) return;
    const uint32_t handle = g57m_sampler_clamped(s, lod_min, lod_max);
    if (handle) b->words[MALI_WORD_SAMPLER + index] = handle;
    else g57e_fail(e, G57M_NO_MEMORY, "too many different samplers");
}

void g57e_bound_function(struct g57e_bound *b, const struct g57m_slots *before, const struct g57m_slots *now) {
    static const struct g57m_slots NONE;
    if (!before) before = &NONE;
    b->new_buffers |= (now->buffer_read & ~before->buffer_read) | (now->buffer_written & ~before->buffer_written);
    for (unsigned i = 0; i < 2; i++) b->new_textures[i] |= (now->texture_read[i] & ~before->texture_read[i]) | (now->texture_written[i] & ~before->texture_written[i]);
}
void g57e_bound_use(struct g57e_encoder *e, struct g57e_bound *b, const struct g57m_slots *s) {
    for (uint32_t left = b->new_buffers & (s->buffer_read | s->buffer_written); left; left &= left - 1) {
        const unsigned i = (unsigned)__builtin_ctz(left);
        if (!b->buffer[i] || b->named[i] == UINT64_MAX) continue;
        g57e_use(e, b->buffer[i], (s->buffer_read >> i & 1 ? G57_READS : 0) | (s->buffer_written >> i & 1 ? G57_WRITES : 0), b->named[i], 0, false);
    }
    b->new_buffers &= ~(s->buffer_read | s->buffer_written);
    for (unsigned w = 0; w < 2; w++) {
        for (uint64_t left = b->new_textures[w] & (s->texture_read[w] | s->texture_written[w]); left; left &= left - 1) {
            const unsigned i = (unsigned)__builtin_ctzll(left);
            struct g57m_texture *const t = b->texture[64 * w + i];
            if (t) g57e_use(e, &t->resource, (s->texture_read[w] >> i & 1 ? G57_READS : 0) | (s->texture_written[w] >> i & 1 ? G57_WRITES : 0), 0, 0, false);
        }
        b->new_textures[w] &= ~(s->texture_read[w] | s->texture_written[w]);
    }
}
