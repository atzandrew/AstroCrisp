/* SPDX-License-Identifier: MIT */
/* Fills, copies and mipmaps. The work is in ../../native/mali_blit.c; here is what Metal's objects and numbers mean.
 *
 * All is done by the GPU, in the order of the calls. What one call writes and a later one touches has a barrier between; what has nothing in common runs side by
 * side. A copy that Metal does not allow (outside of a texture or buffer, formats that don't fit) makes the command buffer fail. */
#include "../g57m_objc.h"
#include "../spi/copies.h"
#include "encoder.h"
#include "mali_blit.h"

@interface AstroG57BlitEncoder : _MTLCommandEncoder <MTLBlitCommandEncoderSPI> {
    struct g57e_encoder e;
    struct mali_blit blit;
    bool ended;
}
@end

static const struct g57m_builtin KERNEL = {"blit", mali_blit_nir, sizeof(struct mali_blit_kernel)};
static const struct mali_program *kernel(void *context, const struct mali_blit_kernel *k) {
    struct g57e_encoder *const e = context;
    const struct g57m_compute_pipeline *const p = g57m_builtin(e->device, &KERNEL, k);
    return p && g57e_stack(e, p->stack) ? &p->program : NULL;
}
static uint32_t view(void *context, const struct mali_texture *t, const struct mali_view *v, uint64_t pixels) {
    struct g57e_encoder *const e = context;
    const uint32_t handle = g57m_take_entries(e->device, t, v, false, pixels, e->recorder.chain.descriptors);
    if (handle) g57m_commands_give_entries(e->commands, handle, 1);
    return handle;
}

/* 'call' again in a new unit, if this one has no room or may not go on with it */
#define ENCODE(call) do {                                                                                                         \
    enum mali_blit_result r_ = MALI_BLIT_FULL;                                                                                    \
    for (unsigned i_ = 0; r_ == MALI_BLIT_FULL && i_ < 3; i_++) {                                                                 \
        if (i_ && !g57e_next(&e)) return;                                                                                         \
        if (i_) mali_blit_next(&blit, &e.recorder);                                                                               \
        r_ = (call);                                                                                                              \
    }                                                                                                                             \
    if (r_ == MALI_BLIT_INVALID) g57e_fail(&e, G57M_INVALID, OUTSIDE);                                                            \
    else if (r_) g57e_fail(&e, G57M_NO_MEMORY, "no memory for a copy");                                                           \
} while (0)
static const char OUTSIDE[] = "a copy reaches outside of a buffer or texture, or the two don't fit together";

/* The same bytes have the same number. A surface can be at several addresses: each texture or buffer that shows it may have its own */
static uint64_t number(const struct g57m_resource *r, uint64_t gpu) {
    return r->surface ? UINT64_C(1) << 63 | (uint64_t)r->surface << 36 | (r->offset + (gpu - r->gpu)) : gpu;
}
/* Everything in Metal is 64 bits wide. What doesn't fit into 32 is beyond every texture, and stays so */
static uint32_t narrow(NSUInteger n) { return n > UINT32_MAX ? UINT32_MAX : (uint32_t)n; }

/* One plane of a texture, in the numbers of its view. 'layer' is the slice, or for a 3D texture the depth of the origin */
struct plane { const struct mali_texture *texture; uint64_t pixels; };
static struct plane plane(const struct g57m_texture *t, bool stencil) {
    return stencil ? (struct plane){&t->stencil, t->stencil_pixels} : (struct plane){&t->layout, t->pixels};
}
static bool side(const struct g57m_texture *t, struct plane p, NSUInteger slice, NSUInteger level, MTLOrigin o, struct mali_blit_side *to) {
    struct mali_place place[16];
    const bool volume = p.texture->dimension == MALI_TEXTURE_DIMENSION_3D;
    const uint64_t bytes = mali_texture_layout(p.texture, place);
    if (!bytes || t->memoryless || t->view.texels || level >= t->view.levels || (volume ? slice != 0 : slice >= t->view.layers || o.z)) return false;
    *to = (struct mali_blit_side){
        .memory = {p.pixels, number(&t->resource, p.pixels), bytes}, .texture = p.texture, .level = t->view.first_level + (uint32_t)level,
        .origin = {narrow(o.x), narrow(o.y), volume ? narrow(o.z) : t->view.first_layer + (uint32_t)slice},
    };
    return true;
}
static uint32_t less(uint32_t size, uint32_t level) { return size >> level ? size >> level : 1; }

@implementation AstroG57BlitEncoder

- (id)initWithCommandBuffer:(id)b {
    if (!(self = [super initWithCommandBuffer:b])) return nil;
    AstroG57CommandBuffer *const c = b;
    g57e_begin(&e, g57m_keep(c->commands), c->encoders++, true);
    blit.tables = g57m_tables(e.device), blit.context = &e, blit.kernel = kernel, blit.view = view;
    mali_blit_next(&blit, &e.recorder);
    return self;
}
- (void)endEncoding {
    if (!ended) ended = true, g57e_end(&e);
    [super endEncoding];
}
- (void)dealloc {
    if (e.commands && !ended) g57e_end(&e); /* the base has complained already */
    g57m_drop(e.commands);
    [super dealloc];
}

/* ---- what the copies have in common ---- */

- (void)use:(struct g57m_resource *)r access:(uint32_t)access from:(uint64_t)from bytes:(uint64_t)bytes {
    if (!g57m_commands_bind(e.commands, r)) g57e_fail(&e, G57M_NO_MEMORY, "no memory for a copy");
    g57e_use(&e, r, access, from, bytes, false);
}
/* NULL texture of a side: the buffer's. Both are named before anything is recorded, since any job can be the last one of a unit */
- (void)copy:(const uint32_t[3])size to:(const struct mali_blit_side *)to of:(struct g57m_resource *)tr from:(const struct mali_blit_side *)from of:(struct g57m_resource *)fr {
    uint64_t at[2], bytes[2];
    if (!mali_blit_reach(to, from->texture, size, &at[0], &bytes[0]) || !mali_blit_reach(from, to->texture, size, &at[1], &bytes[1])) {
        g57e_fail(&e, G57M_INVALID, OUTSIDE);
        return;
    }
    if (!bytes[0] || !bytes[1]) return;
    [self use:tr access:G57_WRITES from:to->memory.gpu - tr->gpu + at[0] bytes:bytes[0]];
    [self use:fr access:G57_READS from:from->memory.gpu - fr->gpu + at[1] bytes:bytes[1]];
    if (g57e_good(&e)) ENCODE(mali_blit_texels(&blit, to, from, size));
}
/* A part of a buffer. NULL for nil, and where it does not reach */
static struct g57m_resource *buffer(id b, NSUInteger offset, struct mali_blit_memory *to) {
    struct g57m_resource *const r = [b astroResource];
    const NSUInteger length = [b length]; /* the resource's own bytes go on to the end of its memory */
    if (!r || offset > length) return NULL;
    return *to = (struct mali_blit_memory){r->gpu + offset, number(r, r->gpu + offset), length - offset}, r;
}
- (void)rows:(id)b offset:(NSUInteger)offset row:(NSUInteger)row image:(NSUInteger)image size:(MTLSize)size texture:(id)texture slice:(NSUInteger)slice level:(NSUInteger)level
      origin:(MTLOrigin)o options:(NSUInteger)options up:(bool)up {
    if (!g57e_good(&e)) return;
    struct g57m_texture *const t = astro_texture(texture);
    struct mali_blit_side rows = {.row_bytes = row, .image_bytes = image}, s;
    struct g57m_resource *const r = buffer(b, offset, &rows.memory);
    /* Rows have one plane. Of a texture with two somebody has to say which */
    const NSUInteger which = options & (MTLBlitOptionDepthFromDepthStencil | MTLBlitOptionStencilFromDepthStencil);
    const bool two = t && t->stencil.format;
    if (!t || !r || (two && (!which || which == 3)) || !side(t, plane(t, two && which == MTLBlitOptionStencilFromDepthStencil), slice, level, o, &s)) {
        g57e_fail(&e, G57M_INVALID, OUTSIDE);
        return;
    }
    const uint32_t n[3] = {narrow(size.width), narrow(size.height), narrow(size.depth)};
    if (s.texture->dimension != MALI_TEXTURE_DIMENSION_3D && n[2] > 1) g57e_fail(&e, G57M_INVALID, OUTSIDE);
    else if (up) [self copy:n to:&s of:&t->resource from:&rows of:r];
    else [self copy:n to:&rows of:r from:&s of:&t->resource];
}
/* 'slices' of one level. A 3D texture has one slice, and then 'depth' counts */
- (void)level:(struct g57m_texture *)a slice:(NSUInteger)as level:(NSUInteger)al origin:(MTLOrigin)ao to:(struct g57m_texture *)b slice:(NSUInteger)bs level:(NSUInteger)bl origin:(MTLOrigin)bo
         size:(MTLSize)size slices:(NSUInteger)slices {
    if (!g57e_good(&e)) return;
    if (!a || !b || !a->stencil.format != !b->stencil.format || (slices > 1 && size.depth > 1)) {
        g57e_fail(&e, G57M_INVALID, OUTSIDE);
        return;
    }
    for (int stencil = 0; stencil < (a->stencil.format ? 2 : 1); stencil++) {
        struct mali_blit_side from, to;
        /* The last slice, too, has to be one of the view's */
        if (!slices || slices > a->view.layers || slices > b->view.layers || as > a->view.layers - slices || bs > b->view.layers - slices ||
            !side(a, plane(a, stencil), as, al, ao, &from) || !side(b, plane(b, stencil), bs, bl, bo, &to)) {
            g57e_fail(&e, G57M_INVALID, OUTSIDE);
            return;
        }
        const uint32_t n[3] = {narrow(size.width), narrow(size.height), narrow(slices > 1 ? slices : size.depth)};
        /* Slices of arrays, or the depth of 3D textures, but not one into the other */
        const int volumes = (from.texture->dimension == MALI_TEXTURE_DIMENSION_3D) + (to.texture->dimension == MALI_TEXTURE_DIMENSION_3D);
        if (n[2] > 1 && volumes != (slices > 1 ? 0 : 2)) {
            g57e_fail(&e, G57M_INVALID, OUTSIDE);
            return;
        }
        [self copy:n to:&to of:&b->resource from:&from of:&a->resource];
    }
}

/* ---- Metal's ---- */

- (void)fillBuffer:(id)b range:(NSRange)range value:(uint8_t)value {
    struct mali_blit_memory to;
    struct g57m_resource *const r = buffer(b, range.location, &to);
    if (!g57e_good(&e) || !range.length) return;
    if (!r || range.length > to.bytes) {
        g57e_fail(&e, G57M_INVALID, OUTSIDE);
        return;
    }
    to.bytes = range.length;
    [self use:r access:G57_WRITES from:range.location bytes:range.length];
    if (g57e_good(&e)) ENCODE(mali_blit_fill(&blit, &to, value));
}
- (void)copyFromBuffer:(id)a sourceOffset:(NSUInteger)ao toBuffer:(id)b destinationOffset:(NSUInteger)bo size:(NSUInteger)size {
    struct mali_blit_memory from, to;
    struct g57m_resource *const f = buffer(a, ao, &from), *const t = buffer(b, bo, &to);
    if (!g57e_good(&e) || !size) return;
    if (!f || !t || size > from.bytes || size > to.bytes) {
        g57e_fail(&e, G57M_INVALID, OUTSIDE);
        return;
    }
    from.bytes = to.bytes = size;
    [self use:t access:G57_WRITES from:bo bytes:size];
    [self use:f access:G57_READS from:ao bytes:size];
    if (g57e_good(&e)) ENCODE(mali_blit_bytes(&blit, &to, &from));
}

- (void)copyFromBuffer:(id)b sourceOffset:(NSUInteger)offset sourceBytesPerRow:(NSUInteger)row sourceBytesPerImage:(NSUInteger)image sourceSize:(MTLSize)size toTexture:(id)t
      destinationSlice:(NSUInteger)slice destinationLevel:(NSUInteger)level destinationOrigin:(MTLOrigin)o options:(NSUInteger)options {
    [self rows:b offset:offset row:row image:image size:size texture:t slice:slice level:level origin:o options:options up:true];
}
- (void)copyFromBuffer:(id)b sourceOffset:(NSUInteger)offset sourceBytesPerRow:(NSUInteger)row sourceBytesPerImage:(NSUInteger)image sourceSize:(MTLSize)size toTexture:(id)t
      destinationSlice:(NSUInteger)slice destinationLevel:(NSUInteger)level destinationOrigin:(MTLOrigin)o {
    [self rows:b offset:offset row:row image:image size:size texture:t slice:slice level:level origin:o options:MTLBlitOptionNone up:true];
}
- (void)copyFromTexture:(id)t sourceSlice:(NSUInteger)slice sourceLevel:(NSUInteger)level sourceOrigin:(MTLOrigin)o sourceSize:(MTLSize)size toBuffer:(id)b
      destinationOffset:(NSUInteger)offset destinationBytesPerRow:(NSUInteger)row destinationBytesPerImage:(NSUInteger)image options:(NSUInteger)options {
    [self rows:b offset:offset row:row image:image size:size texture:t slice:slice level:level origin:o options:options up:false];
}
- (void)copyFromTexture:(id)t sourceSlice:(NSUInteger)slice sourceLevel:(NSUInteger)level sourceOrigin:(MTLOrigin)o sourceSize:(MTLSize)size toBuffer:(id)b
      destinationOffset:(NSUInteger)offset destinationBytesPerRow:(NSUInteger)row destinationBytesPerImage:(NSUInteger)image {
    [self rows:b offset:offset row:row image:image size:size texture:t slice:slice level:level origin:o options:MTLBlitOptionNone up:false];
}

- (void)copyFromTexture:(id)a sourceSlice:(NSUInteger)as sourceLevel:(NSUInteger)al sourceOrigin:(MTLOrigin)ao sourceSize:(MTLSize)size toTexture:(id)b destinationSlice:(NSUInteger)bs
       destinationLevel:(NSUInteger)bl destinationOrigin:(MTLOrigin)bo {
    [self level:astro_texture(a) slice:as level:al origin:ao to:astro_texture(b) slice:bs level:bl origin:bo size:size slices:1];
}
- (void)copyFromTexture:(id)a sourceSlice:(NSUInteger)as sourceLevel:(NSUInteger)al sourceOrigin:(MTLOrigin)ao sourceSize:(MTLSize)size toTexture:(id)b destinationSlice:(NSUInteger)bs
       destinationLevel:(NSUInteger)bl destinationOrigin:(MTLOrigin)bo options:(NSUInteger)options { /* they are about rows */
    [self level:astro_texture(a) slice:as level:al origin:ao to:astro_texture(b) slice:bs level:bl origin:bo size:size slices:1];
}
- (void)copyFromTexture:(id)a sourceSlice:(NSUInteger)as sourceLevel:(NSUInteger)al toTexture:(id)b destinationSlice:(NSUInteger)bs destinationLevel:(NSUInteger)bl
             sliceCount:(NSUInteger)slices levelCount:(NSUInteger)levels {
    struct g57m_texture *const from = astro_texture(a), *const to = astro_texture(b);
    const MTLOrigin zero = {0, 0, 0};
    if (!from || !to) {
        g57e_fail(&e, G57M_INVALID, OUTSIDE);
        return;
    }
    for (NSUInteger i = 0; i < levels && g57e_good(&e); i++) {
        const struct mali_texture *const t[2] = {&from->layout, &to->layout};
        const NSUInteger at[2] = {al + i, bl + i};
        uint32_t size[2][3];
        for (int k = 0; k < 2; k++) {
            const struct mali_view *const v = k ? &to->view : &from->view;
            const uint32_t level = v->first_level + narrow(at[k]);
            if (at[k] >= v->levels) {
                g57e_fail(&e, G57M_INVALID, OUTSIDE);
                return;
            }
            size[k][0] = less(t[k]->width, level), size[k][1] = less(t[k]->height, level), size[k][2] = t[k]->dimension == MALI_TEXTURE_DIMENSION_3D ? less(t[k]->depth, level) : 1;
        }
        if (size[0][0] != size[1][0] || size[0][1] != size[1][1] || size[0][2] != size[1][2]) g57e_fail(&e, G57M_INVALID, "levels of different sizes can't be copied as a whole");
        [self level:from slice:as level:at[0] origin:zero to:to slice:bs level:at[1] origin:zero size:(MTLSize){size[0][0], size[0][1], size[0][2]} slices:slices];
    }
}
/* As many levels and slices as both have, from the first level on where one of them has the size of the other */
- (void)copyFromTexture:(id)a toTexture:(id)b {
    struct g57m_texture *const from = astro_texture(a), *const to = astro_texture(b);
    if (!from || !to) {
        g57e_fail(&e, G57M_INVALID, OUTSIDE);
        return;
    }
    const struct mali_texture *const f = &from->layout, *const t = &to->layout;
    const uint32_t width[2] = {less(f->width, from->view.first_level), less(t->width, to->view.first_level)}, height[2] = {less(f->height, from->view.first_level), less(t->height, to->view.first_level)};
    uint32_t skip[2] = {0, 0};
    const int larger = width[0] > width[1] || height[0] > height[1] ? 0 : 1;
    const uint32_t levels[2] = {from->view.levels, to->view.levels};
    while (skip[larger] < levels[larger] && (less(width[larger], skip[larger]) != width[!larger] || less(height[larger], skip[larger]) != height[!larger])) skip[larger]++;
    if (skip[larger] == levels[larger]) {
        g57e_fail(&e, G57M_INVALID, "no level of one texture has the size of the other");
        return;
    }
    const uint32_t left[2] = {levels[0] - skip[0], levels[1] - skip[1]};
    [self copyFromTexture:a sourceSlice:0 sourceLevel:skip[0] toTexture:b destinationSlice:0 destinationLevel:skip[1]
               sliceCount:from->view.layers < to->view.layers ? from->view.layers : to->view.layers levelCount:left[0] < left[1] ? left[0] : left[1]];
}

- (void)generateMipmapsForTexture:(id)texture {
    if (!g57e_good(&e)) return;
    struct g57m_texture *const t = astro_texture(texture);
    const struct mali_format_info *const f = t ? mali_format_of(t->metal) : NULL;
    struct mali_place place[16];
    const uint64_t bytes = t ? mali_texture_layout(&t->layout, place) : 0;
    if (!f || !bytes || t->memoryless || t->view.texels || !(f->can & MALI_CAN_FILTER) || f->depth || f->compressed) {
        g57e_fail(&e, G57M_INVALID, "mipmaps of a format that can't be filtered and written");
        return;
    }
    const struct mali_blit_memory m = {t->pixels, number(&t->resource, t->pixels), bytes};
    [self use:&t->resource access:G57_READS | G57_WRITES from:t->pixels - t->resource.gpu bytes:bytes];
    if (g57e_good(&e)) ENCODE(mali_blit_mipmaps(&blit, &m, &t->layout, &t->view));
}

/* What the GPU has written is made visible to the CPU for every resource that it can see, at the end of every submission that names it */
- (void)synchronizeResource:(id)r { (void)r; }
- (void)synchronizeTexture:(id)t slice:(NSUInteger)slice level:(NSUInteger)level { (void)t, (void)slice, (void)level; }
/* Textures have one form, for the GPU and the CPU, and are never compressed */
- (void)optimizeContentsForGPUAccess:(id)t { (void)t; }
- (void)optimizeContentsForGPUAccess:(id)t slice:(NSUInteger)slice level:(NSUInteger)level { (void)t, (void)slice, (void)level; }
- (void)optimizeContentsForCPUAccess:(id)t { (void)t; }
- (void)optimizeContentsForCPUAccess:(id)t slice:(NSUInteger)slice level:(NSUInteger)level { (void)t, (void)slice, (void)level; }

- (void)updateFence:(id)f { g57e_fence(&e, [f astroFence], true); }
- (void)waitForFence:(id)f { g57e_fence(&e, [f astroFence], false); }
@end

@implementation AstroG57CommandBuffer (Copies)
- (id)blitCommandEncoder { return [[[AstroG57BlitEncoder alloc] initWithCommandBuffer:self] autorelease]; }
- (id)blitCommandEncoderWithDescriptor:(id)d { return (void)d, [self blitCommandEncoder]; } /* it only has counters to sample, and there are none */
@end
