/* SPDX-License-Identifier: MIT */
/* The Objective-C side of the encoders: what the kinds of them have in common */
#pragma once
#include "../g57m_objc.h"
#include "../spi/encoders.h"
#include "bound.h"

/* The sixteen calls that bind something. 'NAME' is between "set" and the thing: nothing, Vertex, Fragment. B: the struct g57e_bound, E: the encoder */
#define ASTRO_BINDING_CALLS(NAME, E, B)                                                                                                              \
- (void)set##NAME##Buffer:(id)b offset:(NSUInteger)o atIndex:(NSUInteger)i { g57e_bind_buffer(E, B, i, [b astroResource], o); }                      \
- (void)set##NAME##BufferOffset:(NSUInteger)o atIndex:(NSUInteger)i { g57e_bind_offset(B, i, o); }                                                   \
- (void)set##NAME##Buffers:(const id *)b offsets:(const NSUInteger *)o withRange:(NSRange)r {                                                        \
    for (NSUInteger i = 0; i < r.length && i < G57E_BUFFERS; i++) g57e_bind_buffer(E, B, r.location + i, [b[i] astroResource], o[i]);                \
}                                                                                                                                                    \
- (void)set##NAME##Bytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i { g57e_bind_bytes(E, B, i, p, n); }                              \
- (void)set##NAME##Texture:(id)t atIndex:(NSUInteger)i { g57e_bind_texture(E, B, i, astro_texture(t)); }                                             \
- (void)set##NAME##Textures:(const id *)t withRange:(NSRange)r {                                                                                     \
    for (NSUInteger i = 0; i < r.length && i < G57E_TEXTURES; i++) g57e_bind_texture(E, B, r.location + i, astro_texture(t[i]));                     \
}                                                                                                                                                    \
- (void)set##NAME##SamplerState:(id)s atIndex:(NSUInteger)i { g57e_bind_sampler(E, B, i, [s astroSampler]); }                                        \
- (void)set##NAME##SamplerStates:(const id *)s withRange:(NSRange)r {                                                                                \
    for (NSUInteger i = 0; i < r.length && i < G57E_SAMPLERS; i++) g57e_bind_sampler(E, B, r.location + i, [s[i] astroSampler]);                     \
}                                                                                                                                                    \
- (void)set##NAME##SamplerState:(id)s lodMinClamp:(float)low lodMaxClamp:(float)high atIndex:(NSUInteger)i {                                         \
    g57e_bind_sampler_clamped(E, B, i, [s astroSampler], low, high);                                                                                 \
}                                                                                                                                                    \
- (void)set##NAME##SamplerStates:(const id *)s lodMinClamps:(const float *)low lodMaxClamps:(const float *)high withRange:(NSRange)r {               \
    for (NSUInteger i = 0; i < r.length && i < G57E_SAMPLERS; i++) g57e_bind_sampler_clamped(E, B, r.location + i, [s[i] astroSampler], low[i], high[i]); \
}

/* What a program names because its functions reach it through argument buffers. Order between command buffers counts for resources, not for what lies in a heap */
static inline void astro_use_resource(struct g57e_encoder *e, id r, NSUInteger usage) {
    struct g57m_resource *const o = [r astroResource];
    if (!o) return;
    if (!g57m_commands_bind(e->commands, o)) e->failed = true;
    g57e_use(e, o, (usage & (MTLResourceUsageRead | MTLResourceUsageSample) ? G57_READS : 0) | (usage & MTLResourceUsageWrite ? G57_WRITES : 0), 0, 0, false);
}
static inline void astro_use_heap(struct g57e_encoder *e, id h) {
    struct g57m_resource *const o = [h astroResource];
    if (!o) return;
    if (!g57m_commands_bind(e->commands, o)) e->failed = true;
    g57e_use(e, o, G57_READS | G57_WRITES, 0, 0, true);
}
/* Like those of the whole command buffer: its units all see them */
static inline void astro_use_set(struct g57e_encoder *e, id set) {
    struct g57m_list *const l = [set astroList];
    if (l && !g57m_add_residency(e->commands, l)) e->failed = true;
    g57m_drop(l);
}
