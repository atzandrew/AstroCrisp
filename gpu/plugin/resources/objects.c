/* SPDX-License-Identifier: MIT */
/* Buffers, heaps and textures: whose memory they have, and what goes back when */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "../g57_claims.h"
#include "objects.h"

#define UP(n, to) (((n) + (to) - 1) & -(uint64_t)(to))

/* ---- heaps ---- */

static void heap_gone(struct g57m_object *o) {
    struct g57m_heap *const h = (struct g57m_heap *)o;
    g57m_give(h->resource.device, &h->piece);
    pthread_mutex_destroy(&h->lock), free(h->gap), free(h);
}
static void resource_init(struct g57m_resource *r, struct g57m_device *d, void (*gone)(struct g57m_object *)) {
    g57m_object_init(&r->object, gone);
    r->device = d, r->root = r;
}
static void resource_has(struct g57m_resource *r, const struct g57m_piece *p, enum g57m_place place, bool tracked) {
    r->gpu = p->gpu, r->bytes = p->bytes, r->cpu = place == G57M_PRIVATE ? NULL : p->cpu, r->handle = p->handle, r->offset = p->offset;
    r->cached = place == G57M_SHARED, r->writable = true, r->tracked = tracked;
}
struct g57m_heap *g57m_heap_make(struct g57m_device *d, const struct g57m_want *w, uint64_t bytes, bool placement) {
    struct g57m_heap *const h = calloc(1, sizeof(*h));
    if (!h) return NULL;
    /* a memory object of its own: then it can be purged, and no neighbour is in its ranges */
    if (!(h->gap = malloc(8 * sizeof(*h->gap))) || !g57m_take_own(d, w->place, bytes, G57_PAGE, &h->piece)) return free(h->gap), free(h), NULL;
    resource_init(&h->resource, d, heap_gone);
    resource_has(&h->resource, &h->piece, w->place, w->tracked);
    pthread_mutex_init(&h->lock, NULL);
    h->placement = placement, h->room = 8, h->gaps = 1, h->gap[0] = (struct g57m_gap){0, h->piece.bytes};
    return h;
}
static bool heap_take(struct g57m_heap *h, uint64_t bytes, uint64_t align, uint64_t offset, uint64_t *at) {
    bool there = false;
    bytes = UP(bytes, G57M_HEAP_ALIGN);
    if (align < G57M_HEAP_ALIGN) align = G57M_HEAP_ALIGN;
    pthread_mutex_lock(&h->lock);
    if (h->placement) {
        there = !(offset % align) && offset <= h->piece.bytes && bytes <= h->piece.bytes - offset, *at = offset;
    } else {
        for (uint32_t i = 0; i < h->gaps && !there; i++) {
            struct g57m_gap *const g = &h->gap[i], all = *g;
            const uint64_t from = UP(g->from, align);
            if (from > g->to || bytes > g->to - from) continue;
            if (from > all.from && from + bytes < all.to) { /* cut in two */
                if (h->gaps == h->room) {
                    struct g57m_gap *const n = realloc(h->gap, 2 * h->room * sizeof(*n));
                    if (!n) break;
                    h->gap = n, h->room *= 2;
                }
                memmove(&h->gap[i + 1], &h->gap[i], (h->gaps++ - i) * sizeof(*h->gap));
                h->gap[i].to = from, h->gap[i + 1].from = from + bytes;
            } else if (from > all.from) g->to = from;
            else if (from + bytes < all.to) g->from = from + bytes;
            else memmove(g, g + 1, (--h->gaps - i) * sizeof(*g));
            there = true, *at = from;
        }
    }
    if (there) h->used += bytes;
    pthread_mutex_unlock(&h->lock);
    return there;
}
static void heap_give(struct g57m_heap *h, uint64_t at, uint64_t bytes) {
    bytes = UP(bytes, G57M_HEAP_ALIGN);
    pthread_mutex_lock(&h->lock);
    h->used -= bytes;
    if (!h->placement) {
        uint32_t i = 0;
        while (i < h->gaps && h->gap[i].from < at) i++;
        const bool before = i && h->gap[i - 1].to == at, behind = i < h->gaps && h->gap[i].from == at + bytes;
        if (before && behind) h->gap[i - 1].to = h->gap[i].to, memmove(&h->gap[i], &h->gap[i + 1], (--h->gaps - i) * sizeof(*h->gap));
        else if (before) h->gap[i - 1].to = at + bytes;
        else if (behind) h->gap[i].from = at;
        else {
            struct g57m_gap *const n = h->gaps == h->room ? realloc(h->gap, 2 * h->room * sizeof(*n)) : h->gap;
            if (n) { /* without memory for the note, the part is lost until the heap goes */
                if (h->gaps == h->room) h->room *= 2;
                h->gap = n;
                memmove(&n[i + 1], &n[i], (h->gaps++ - i) * sizeof(*n)), n[i] = (struct g57m_gap){at, at + bytes};
            }
        }
    }
    pthread_mutex_unlock(&h->lock);
}
uint64_t g57m_heap_used(struct g57m_heap *h) {
    pthread_mutex_lock(&h->lock);
    const uint64_t n = h->used;
    pthread_mutex_unlock(&h->lock);
    return n;
}
uint64_t g57m_heap_largest(struct g57m_heap *h, uint64_t align) {
    uint64_t most = 0;
    if (align < G57M_HEAP_ALIGN) align = G57M_HEAP_ALIGN;
    if (align & (align - 1)) return 0;
    pthread_mutex_lock(&h->lock);
    for (uint32_t i = 0; i < h->gaps && !h->placement; i++) {
        const uint64_t from = UP(h->gap[i].from, align);
        if (from < h->gap[i].to && h->gap[i].to - from > most) most = h->gap[i].to - from;
    }
    pthread_mutex_unlock(&h->lock);
    return most;
}

/* ---- whose memory it is ---- */

static bool from_make(struct g57m_from *f, struct g57m_resource *r, const struct g57m_want *w, uint64_t bytes, uint64_t align) {
    struct g57m_device *const d = r->device;
    atomic_init(&f->given, false), atomic_init(&f->state, 2);
    if (w->heap) {
        struct g57m_resource *const h = &w->heap->resource;
        if (!heap_take(w->heap, bytes, align, w->offset, &f->at)) return false;
        f->heap = g57m_keep(w->heap), f->bytes = bytes;
        r->gpu = h->gpu + f->at, r->bytes = bytes, r->cpu = h->cpu ? (uint8_t *)h->cpu + f->at : NULL, r->handle = h->handle, r->offset = h->offset + f->at;
        r->cached = h->cached, r->writable = true;
        /* resources of a heap may share bytes, so the heap is what has an order */
        if ((r->tracked = h->tracked && w->tracked)) r->root = h;
        return true;
    }
    if (w->under) {
        struct g57m_resource *const u = w->under;
        if (w->offset > u->bytes || bytes > u->bytes - w->offset) return false;
        f->under = g57m_keep(u);
        r->gpu = u->gpu + w->offset, r->bytes = bytes, r->cpu = u->cpu ? (uint8_t *)u->cpu + w->offset : NULL, r->handle = u->handle, r->offset = u->offset + w->offset;
        r->surface = u->surface, r->tracked = u->tracked, r->cached = u->cached, r->writable = u->writable, r->root = u->root;
        return true;
    }
    if (!g57m_take(d, w->place, bytes, align, &f->piece)) return false;
    resource_has(r, &f->piece, w->place, w->tracked);
    return true;
}
void g57m_from_alias(struct g57m_from *f) {
    if (f->heap && !f->heap->placement && !atomic_exchange(&f->given, true)) heap_give(f->heap, f->at, f->bytes);
}
static void from_gone(struct g57m_from *f, struct g57m_device *d) {
    if (f->heap && !atomic_exchange(&f->given, true)) heap_give(f->heap, f->at, f->bytes);
    g57m_give(d, &f->piece);
    g57m_drop(f->heap), g57m_drop(f->under);
}
uint32_t g57m_purge(struct g57m_resource *r, struct g57m_from *f, uint32_t state) {
    enum { KEEP = 1, NON_VOLATILE = 2 };
    enum g57_purge before;
    if (state < KEEP || state > 4) state = KEEP;
    /* A part of a heap goes with its heap, somebody else's memory with that, and a surface has calls of its own for it */
    if (f && (f->heap || f->under || !f->piece.bytes)) return r->surface && !g57k_purge(r->device->kernel, r->handle, G57_PURGE_ASK, &before) && before ? before + 1 : NON_VOLATILE;
    /* A small one shares pages with others. Volatile only allows that it is lost, so it is right to remember it and lose nothing */
    if (f && f->piece.slab) return state == KEEP ? atomic_load(&f->state) : atomic_exchange(&f->state, (uint8_t)state);
    return g57k_purge(r->device->kernel, r->handle, (enum g57_purge)(state - 1), &before) || !before ? NON_VOLATILE : before + 1;
}

/* ---- buffers ---- */

static void buffer_gone(struct g57m_object *o) {
    struct g57m_buffer *const b = (struct g57m_buffer *)o;
    void *const cpu = b->resource.cpu;
    from_gone(&b->from, b->resource.device);
    if (b->done) b->done(b->context, cpu, b->length);
    free(b);
}
struct g57m_buffer *g57m_buffer_make(struct g57m_device *d, const struct g57m_want *w, uint64_t length) {
    struct g57m_buffer *const b = length && length <= d->info->largest_memory ? calloc(1, sizeof(*b)) : NULL;
    if (!b) return NULL;
    resource_init(&b->resource, d, buffer_gone);
    if (!from_make(&b->from, &b->resource, w, length, G57M_HEAP_ALIGN)) return free(b), NULL;
    return b->length = length, b;
}
struct g57m_buffer *g57m_buffer_import(struct g57m_device *d, bool tracked, void *cpu, uint64_t length, void (*done)(void *, void *, uint64_t), void *context) {
    struct g57m_buffer *const b = calloc(1, sizeof(*b));
    bool writes;
    if (!b) return NULL;
    if (!g57m_take_import(d, cpu, length, &writes, &b->from.piece)) return free(b), NULL;
    resource_init(&b->resource, d, buffer_gone);
    resource_has(&b->resource, &b->from.piece, G57M_SHARED, tracked);
    atomic_init(&b->from.state, 2);
    b->resource.writable = writes, b->length = length, b->done = done, b->context = context;
    return b;
}

/* ---- textures ---- */

enum { D1, D1_ARRAY, D2, D2_ARRAY, D2_SAMPLES, CUBE, CUBE_ARRAY, D3, D2_SAMPLES_ARRAY, TEXELS, TYPES }; /* MTLTextureType */
enum { USAGE_READ = 1, USAGE_WRITE = 2, USAGE_TARGET = 4 };
enum { MALI_CUBE = 0, MALI_1D = 1, MALI_2D = 2, MALI_3D = 3 }; /* enum mali_texture_dimension of v9.xml; the test compares them */
static const uint8_t dimension_of[TYPES] = {MALI_1D, MALI_1D, MALI_2D, MALI_2D, MALI_2D, MALI_CUBE, MALI_CUBE, MALI_3D, MALI_2D, MALI_2D};

/* Metal's 0, 1, red... to Mesa's x, y, z, w, 0, 1, through what the format itself does with its channels */
static bool swizzle(uint8_t to[4], const uint8_t metal[4], const struct mali_format_info *f) {
    for (unsigned i = 0; i < 4; i++) {
        if (metal[i] > 5) return false;
        to[i] = metal[i] < 2 ? 4 + metal[i] : f->swizzle[metal[i] - 2];
    }
    return true;
}
static void usage(struct g57m_plan *p, uint32_t u) {
    p->any = !(u & (USAGE_READ | USAGE_WRITE | USAGE_TARGET));
    p->writes = (u & USAGE_WRITE || p->any) && p->format->can & MALI_CAN_WRITE && p->layout.samples == 1;
    p->targets = (u & USAGE_TARGET || p->any) && p->format->can & MALI_CAN_TARGET;
}
const char *g57m_plan(struct g57m_device *d, const struct g57m_look *l, struct g57m_plan *p) {
    const struct g57_limits most = g57_limits(d->info);
    const struct mali_format_info *const f = mali_format_of(l->format);
    struct mali_place at[16];
    memset(p, 0, sizeof(*p));
    if (!f) return "the GPU has no such pixel format";
    if (l->type >= TYPES) return "there is no such type of texture";
    const uint8_t dimension = dimension_of[l->type];
    const bool cube = l->type == CUBE || l->type == CUBE_ARRAY, samples = l->type == D2_SAMPLES || l->type == D2_SAMPLES_ARRAY;
    const bool array = l->type == D1_ARRAY || l->type == D2_ARRAY || l->type == CUBE_ARRAY || l->type == D2_SAMPLES_ARRAY;
    if (!l->width || !l->height || !l->depth || !l->slices || !l->levels) return "it has no size";
    if (l->type == TEXELS) {
        if (!(f->can & MALI_CAN_BUFFER)) return "this format can't be in a texture buffer";
        if (l->width > most.texture_buffer || l->height != 1) return "too many texels";
    } else {
        const uint32_t width = dimension == MALI_1D ? most.width_1d : dimension == MALI_3D ? most.width_3d : cube ? most.cube : most.width_2d;
        const uint32_t height = dimension == MALI_1D ? 1 : dimension == MALI_3D ? most.height_3d : cube ? most.cube : most.height_2d;
        if (l->width > width || l->height > height) return "it is larger than the limits of the device";
    }
    if (l->depth > (dimension == MALI_3D ? most.depth_3d : 1) || l->slices > (array ? most.layers / (cube ? 6 : 1) : 1)) return "too deep, or too many slices, for its type";
    if (cube && l->width != l->height) return "a cube's sides are squares";
    if (samples ? l->samples != 4 : l->samples != 1) return "the GPU has 1 or 4 samples, and 4 only for the types that say so";
    if (samples && !(f->can & MALI_CAN_SAMPLES)) return "this format has no samples";
    uint64_t side = l->width > l->height ? l->width : l->height;
    if (l->depth > side) side = l->depth;
    if (l->levels > (samples || l->type == TEXELS ? 1 : 64 - (unsigned)__builtin_clzll(side))) return "too many levels";
    if (f->compressed && (dimension == MALI_1D || dimension == MALI_3D)) return "a compressed texture has two dimensions";
    if (f->depth && dimension == MALI_3D) return "a depth texture has two dimensions";
    if (l->usage & USAGE_WRITE && !(f->can & MALI_CAN_WRITE)) return "a shader can't write this format";
    if (l->usage & USAGE_WRITE && samples) return "a shader can't write samples";
    if (l->usage & USAGE_TARGET && (!(f->can & MALI_CAN_TARGET) || l->type == TEXELS)) return "the GPU can't draw to this format";
    if (l->memoryless && (!(l->usage & USAGE_TARGET) || l->usage & (USAGE_READ | USAGE_WRITE))) return "a memoryless texture is only for drawing";
    p->format = f, p->memoryless = l->memoryless;
    p->layout = (struct mali_texture){.format = f->pipe, .dimension = dimension, .tiled = !l->row_bytes && dimension != MALI_1D && l->type != TEXELS, .width = (uint32_t)l->width,
        .height = (uint32_t)l->height, .depth = (uint32_t)l->depth, .layers = (uint32_t)l->slices * (cube ? 6 : 1), .levels = l->levels, .samples = l->samples};
    p->view = (struct mali_view){.format = f->pipe, .dimension = dimension, .levels = l->levels, .layers = p->layout.layers};
    if (!swizzle(p->view.swizzle, l->swizzle, f)) return "there is no such swizzle";
    usage(p, l->usage);
    if (l->type == TEXELS) {
        /* rows of 4096 texels without a gap, as shaders count them */
        const uint32_t texels = (uint32_t)l->width, rows = (texels + MALI_BUFFER_WIDTH - 1) / MALI_BUFFER_WIDTH;
        p->view.texels = texels, p->layout.height = rows, p->layout.width = rows > 1 ? MALI_BUFFER_WIDTH : texels;
        p->layout.row_bytes = MALI_BUFFER_WIDTH * f->block_bytes, p->bytes = (uint64_t)texels * f->block_bytes;
        if (l->row_bytes && l->row_bytes < p->bytes) return "the row is too short";
        return mali_view_size(&p->layout, &p->view, p->writes) ? NULL : "the GPU can't read it there";
    }
    if (l->row_bytes) { /* in somebody else's memory */
        const uint64_t row = (l->width + f->block_width - 1) / f->block_width * f->block_bytes, rows = (l->height + f->block_height - 1) / f->block_height;
        if (l->row_bytes % G57M_ROW_ALIGN) return "the GPU needs rows that are a multiple of 64 bytes";
        if (l->row_bytes < row || l->row_bytes > UINT32_MAX / 2) return "the rows are too short or too long";
        if (dimension != MALI_2D || l->levels > 1 || samples || p->layout.layers > 1) return "in rows there is only one level of one two-dimensional picture";
        if (f->stencil || f->compressed) return "this format has no rows";
        p->layout.row_bytes = (uint32_t)l->row_bytes, p->bytes = l->row_bytes * (rows - 1) + row;
        if (!mali_texture_layout(&p->layout, at)) return "the GPU can't read such rows";
        return NULL;
    }
    if (!(p->bytes = mali_texture_layout(&p->layout, at))) return "the GPU can't have such a texture";
    if (f->stencil) {
        p->stencil = p->layout, p->stencil.format = f->stencil, p->stencil_at = UP(p->bytes, G57M_HEAP_ALIGN);
        const uint64_t more = mali_texture_layout(&p->stencil, at);
        if (!more) return "the GPU can't have such a stencil";
        p->bytes = p->stencil_at + more;
    }
    return p->bytes > d->info->largest_memory ? "it is larger than one piece of memory can be" : NULL;
}

static void image_gone(struct g57m_object *o) {
    struct g57m_image *const t = (struct g57m_image *)o;
    struct g57m_device *const d = t->texture.resource.device;
    if (t->entries) g57m_give_entries(d, t->texture.handle, t->entries);
    g57m_give(d, &t->parts);
    from_gone(&t->from, d);
    free(t);
}
/* What the GPU finds in the table */
static bool image_entries(struct g57m_image *t, const struct g57m_plan *p) {
    struct g57m_device *const d = t->texture.resource.device;
    if (!(p->format->can & MALI_CAN_SAMPLE)) return true;
    t->texture.writes = p->writes && t->texture.resource.writable;
    const uint32_t size = mali_view_size(&t->texture.layout, &t->texture.view, t->texture.writes);
    if (!size || !g57m_take_dirty(d, G57M_TABLES, size, 64, &t->parts)) return false;
    if (!(t->texture.handle = g57m_describe(d, &t->texture.layout, &t->texture.view, t->texture.writes, t->texture.pixels, (struct mali_ptr){t->parts.gpu, t->parts.cpu}))) return false;
    t->entries = 1 + (t->texture.writes ? t->texture.view.levels : 0);
    return true;
}
struct g57m_image *g57m_image_make(struct g57m_device *d, const struct g57m_want *w, const struct g57m_plan *p, uint32_t metal) {
    struct g57m_image *const t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    resource_init(&t->texture.resource, d, image_gone);
    t->texture.layout = p->layout, t->texture.stencil = p->stencil, t->texture.view = p->view, t->texture.metal = metal, t->texture.memoryless = p->memoryless;
    if (p->memoryless) return atomic_init(&t->from.given, false), atomic_init(&t->from.state, 2), t;
    if (!from_make(&t->from, &t->texture.resource, w, p->bytes, G57M_HEAP_ALIGN)) return free(t), NULL;
    t->texture.pixels = t->texture.resource.gpu;
    if (p->stencil.format) t->texture.stencil_pixels = t->texture.pixels + p->stencil_at;
    if (!image_entries(t, p)) return g57m_drop(t), NULL;
    return t;
}
const char *g57m_plan_view(struct g57m_image *of, const struct g57m_look *look, uint32_t format, uint32_t type, struct g57m_range levels, struct g57m_range slices,
                           const uint8_t swizzles[4], float min_lod, struct g57m_plan *p) {
    /* what each type can be seen as */
    static const uint16_t as[TYPES] = {
        [D1] = 1 << D1 | 1 << D1_ARRAY, [D1_ARRAY] = 1 << D1 | 1 << D1_ARRAY, [D2] = 1 << D2 | 1 << D2_ARRAY,
        [D2_ARRAY] = 1 << D2 | 1 << D2_ARRAY | 1 << CUBE | 1 << CUBE_ARRAY, [CUBE] = 1 << D2 | 1 << D2_ARRAY | 1 << CUBE | 1 << CUBE_ARRAY,
        [CUBE_ARRAY] = 1 << D2 | 1 << D2_ARRAY | 1 << CUBE | 1 << CUBE_ARRAY, [D3] = 1 << D3, [D2_SAMPLES] = 1 << D2_SAMPLES | 1 << D2_SAMPLES_ARRAY,
        [D2_SAMPLES_ARRAY] = 1 << D2_SAMPLES | 1 << D2_SAMPLES_ARRAY, [TEXELS] = 1 << TEXELS};
    const struct g57m_texture *const t = &of->texture;
    const struct mali_format_info *const f = mali_format_of(format);
    memset(p, 0, sizeof(*p));
    if (!f) return "the GPU has no such pixel format";
    if (type >= TYPES || look->type >= TYPES || !(as[look->type] >> type & 1)) return "a texture can't be seen as one of that type";
    if (t->memoryless) return "a memoryless texture has no views";
    if (!levels.count || levels.first >= t->view.levels || levels.count > t->view.levels - levels.first) return "it has no such levels";
    if (!slices.count || slices.first >= t->view.layers || slices.count > t->view.layers - slices.first) return "it has no such slices";
    if (type == CUBE ? slices.count != 6 : type == CUBE_ARRAY ? slices.count % 6 != 0 : type != D1_ARRAY && type != D2_ARRAY && type != D2_SAMPLES_ARRAY && slices.count != 1)
        return "the slices don't fit its type";
    const bool stencil = format == 261; /* X32_Stencil8: the other half of Depth32Float_Stencil8 */
    if (stencil && !t->stencil.format) return "it has no stencil";
    p->format = f, p->layout = stencil ? t->stencil : t->layout, p->stencil = t->stencil, p->view = t->view;
    p->view.format = f->pipe, p->view.dimension = dimension_of[type], p->view.first_level += (uint32_t)levels.first, p->view.levels = (uint32_t)levels.count;
    p->view.first_layer += (uint32_t)slices.first, p->view.layers = (uint32_t)slices.count, p->view.min_lod = min_lod;
    if (f->stencil && !t->stencil.format) return "it has no stencil";
    if (p->stencil.format && !f->stencil && !stencil) p->stencil = (struct mali_texture){0}; /* only its depth is seen */
    if (!swizzle(p->view.swizzle, swizzles, f)) return "there is no such swizzle";
    usage(p, look->usage);
    return mali_view_size(&p->layout, &p->view, p->writes) ? NULL : "the format's pixels have another size or shape";
}
struct g57m_image *g57m_image_view(struct g57m_image *of, const struct g57m_plan *p, uint32_t metal) {
    struct g57m_image *const t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    struct g57m_resource *const r = &t->texture.resource, *const u = &of->texture.resource;
    resource_init(r, u->device, image_gone);
    atomic_init(&t->from.given, false), atomic_init(&t->from.state, 2);
    t->from.under = g57m_keep(u);
    r->root = u->root, r->gpu = u->gpu, r->bytes = u->bytes, r->cpu = u->cpu, r->handle = u->handle, r->offset = u->offset;
    r->surface = u->surface, r->tracked = u->tracked, r->cached = u->cached, r->writable = u->writable;
    t->texture.layout = p->layout, t->texture.stencil = p->stencil, t->texture.view = p->view, t->texture.metal = metal;
    t->texture.stencil_pixels = p->stencil.format ? of->texture.stencil_pixels : 0;
    t->texture.pixels = metal == 261 ? of->texture.stencil_pixels : of->texture.pixels;
    if (!image_entries(t, p)) return g57m_drop(t), NULL;
    return t;
}

const char *g57m_image_copy(struct g57m_image *image, bool store, const struct g57m_box *b, uint64_t level, uint64_t layer, void *rows, uint64_t row_bytes, uint64_t image_bytes) {
    const struct g57m_texture *const t = &image->texture;
    const struct mali_format_info *const f = mali_format_of(t->metal);
    const bool solid = t->layout.dimension == MALI_3D;
    if (!t->resource.cpu) return "the CPU can't reach a private or memoryless texture";
    if (f->stencil || t->layout.samples > 1) return "a texture with a stencil beside its depth, or with samples, can't be copied by the CPU";
    if (!rows || level >= t->view.levels || (solid ? layer != 0 : layer >= t->view.layers)) return "it has no such level or slice";
    if (store && !t->resource.writable) return "it can only be read";
    const uint32_t l = t->view.first_level + (uint32_t)level;
#define LEVEL(n) ((n) >> l ? (n) >> l : 1)
    const uint64_t width = t->view.texels ? t->view.texels : LEVEL(t->layout.width), height = t->view.texels ? 1 : LEVEL(t->layout.height), depth = solid ? LEVEL(t->layout.depth) : 1;
    if (!b->width || !b->height || !b->depth) return NULL;
#define WHOLE(n, block) (((n) + (block) - 1) / (block) * (block)) /* the last block may stick out */
    if (b->x >= width || b->width > WHOLE(width, f->block_width) - b->x || b->y >= height || b->height > WHOLE(height, f->block_height) - b->y || b->z >= depth || b->depth > depth - b->z)
        return "the region is not inside the texture";
    if (b->x % f->block_width || b->y % f->block_height) return "the region doesn't begin at a block";
    const uint64_t columns = (b->width + f->block_width - 1) / f->block_width, lines = (b->height + f->block_height - 1) / f->block_height, least = columns * f->block_bytes;
    if (lines > 1 && row_bytes < least) return "the rows are too short";
    if (lines == 1 && row_bytes < least) row_bytes = least;
    if (b->depth > 1 && image_bytes < row_bytes * (lines - 1) + least) return "the images are too small";
    if (t->view.texels) { /* one long row */
        uint8_t *const at = (uint8_t *)t->resource.cpu + b->x * f->block_bytes;
        store ? memcpy(at, rows, least) : memcpy(rows, at, least);
        return NULL;
    }
    if (row_bytes > UINT32_MAX) return "the rows are too long";
    /* a view of the stencil begins elsewhere */
    uint8_t *const pixels = (uint8_t *)t->resource.cpu + (t->pixels - t->resource.gpu);
    for (uint64_t z = 0; z < b->depth; z++) {
        const struct mali_cpu_copy c = {.level = l, .layer = (uint32_t)(solid ? b->z + z : t->view.first_layer + layer), .x = (uint32_t)b->x, .y = (uint32_t)b->y,
            .width = (uint32_t)b->width, .height = (uint32_t)b->height, .row_bytes = (uint32_t)row_bytes, .rows = (uint8_t *)rows + z * image_bytes, .pixels = pixels};
        store ? mali_texture_write(&t->layout, &c) : mali_texture_read(&t->layout, &c);
    }
    return NULL;
}
