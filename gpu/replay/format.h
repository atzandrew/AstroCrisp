/* A recording: records one after the other, each a tag, its length and that many bytes. Little endian, structs as the ABI of ARM's
 * 64 bit has them (the same in macOS and Linux for all that is used here). Which structs: Malum's mfcs.h, of one version. 'HEAD' has their sizes.
 *
 *   HEAD  the sizes, the program's name
 *   BLOB  id, size, runs of bytes with the zeros between them left out
 *   PIPE  id, render or compute, how it was made
 *   UNIT  one job of the GPU with all it needs: the memory it can reach before and after, then a dispatch or a pass */
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "air2nir.h"
#include "mfcs.h"

#define TAG(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
enum { REC_HEAD = TAG('H', 'E', 'A', 'D'), REC_BLOB = TAG('B', 'L', 'O', 'B'), REC_PIPE = TAG('P', 'I', 'P', 'E'), REC_UNIT = TAG('U', 'N', 'I', 'T') };
enum { REC_VERSION = 1 };
enum rec_step { STEP_END, STEP_DRAW, STEP_COUNT, STEP_BARRIER, STEP_COLOR_STORE, STEP_ZS_STORE, STEP_DEPTH_RESOLVE };

struct rec_header { uint32_t tag, zero; uint64_t length; };
struct rec_sizes { uint32_t version, bindings, pipeline, pass, state, draw, constants, input; };
static inline struct rec_sizes rec_sizes(void) {
    return (struct rec_sizes){REC_VERSION, sizeof(struct mfcs_bindings), sizeof(struct mfrp_pipeline_desc), sizeof(struct mfrp_pass_desc), sizeof(struct mfrp_draw_state),
                              sizeof(struct mfrp_draw), sizeof(struct mf_air_constants), sizeof(struct mf_air_stage_input)};
}

struct rec_id { uint64_t a, b; }; /* of what is inside. {0, 0}: none */
static inline struct rec_id rec_hash(const void *data, uint64_t size) {
    const uint8_t *p = data;
    struct rec_id h = {0x9e3779b97f4a7c15ull ^ size, 0xc2b2ae3d27d4eb4full + size};
    for (uint64_t i = 0; i < size; i += 8) {
        uint64_t w = 0;
        memcpy(&w, p + i, size - i < 8 ? size - i : 8);
        h.a = (h.a ^ w) * 0xff51afd7ed558ccdull, h.a ^= h.a >> 32;
        h.b = (h.b + w) * 0xc4ceb9fe1a85ec53ull, h.b ^= h.b >> 29;
    }
    if (!h.a && !h.b) h.a = 1;
    return h;
}
static inline int rec_same(struct rec_id x, struct rec_id y) { return x.a == y.a && x.b == y.b; }
static inline int rec_none(struct rec_id x) { return !x.a && !x.b; }

/* bytes that grow */
struct rec_out { uint8_t *data; size_t size, room; int failed; };
static inline void put(struct rec_out *o, const void *data, size_t size) {
    if (o->failed) return;
    if (o->size + size > o->room) {
        const size_t room = (o->size + size) * 2;
        uint8_t *p = realloc(o->data, room);
        if (!p) { o->failed = 1; return; }
        o->data = p, o->room = room;
    }
    if (size) memcpy(o->data + o->size, data, size);
    o->size += size;
}
static inline void put_u32(struct rec_out *o, uint32_t v) { put(o, &v, 4); }
static inline void put_u64(struct rec_out *o, uint64_t v) { put(o, &v, 8); }
static inline void put_text(struct rec_out *o, const char *s) {
    const uint32_t n = s ? (uint32_t)strlen(s) : 0;
    put_u32(o, n), put(o, s ? s : "", n);
}
/* Most of the structs, and much of a picture, is zeros: {offset, length, bytes}... {size, 0} */
static inline void put_sparse(struct rec_out *o, const void *data, uint64_t size) {
    const uint8_t *p = data;
    static const uint8_t zero[64];
    for (uint64_t i = 0; i < size;) {
        while (i + 64 <= size && !memcmp(p + i, zero, 64)) i += 64;
        uint64_t end = i;
        while (end < size && !(end + 64 <= size && !memcmp(p + end, zero, 64))) end += end + 64 <= size ? 64 : size - end;
        if (end > i) put_u64(o, i), put_u64(o, end - i), put(o, p + i, end - i);
        i = end;
    }
    put_u64(o, size), put_u64(o, 0);
}

struct rec_in { const uint8_t *at, *end; int failed; };
static inline const void *get(struct rec_in *in, uint64_t size) {
    if (in->failed || size > (uint64_t)(in->end - in->at)) { in->failed = 1; return NULL; }
    const void *p = in->at;
    in->at += size;
    return p;
}
static inline uint32_t get_u32(struct rec_in *in) { uint32_t v = 0; const void *p = get(in, 4); if (p) memcpy(&v, p, 4); return v; }
static inline uint64_t get_u64(struct rec_in *in) { uint64_t v = 0; const void *p = get(in, 8); if (p) memcpy(&v, p, 8); return v; }
static inline struct rec_id get_id(struct rec_in *in) { struct rec_id i; i.a = get_u64(in), i.b = get_u64(in); return i; }
static inline char *get_text(struct rec_in *in) {
    const uint32_t n = get_u32(in);
    const void *p = get(in, n);
    char *s = calloc(1, (size_t)n + 1);
    if (s && p) memcpy(s, p, n);
    return s;
}
/* into 'to', which is zeros */
static inline void get_sparse(struct rec_in *in, void *to, uint64_t size) {
    for (;;) {
        const uint64_t at = get_u64(in), n = get_u64(in);
        if (in->failed) return;
        if (!n) { in->failed |= at != size; return; }
        if (at > size || n > size - at) { in->failed = 1; return; }
        const void *p = get(in, n);
        if (p) memcpy((uint8_t *)to + at, p, n);
    }
}
