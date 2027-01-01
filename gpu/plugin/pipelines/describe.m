/* SPDX-License-Identifier: MIT */
/* Metal's descriptors of pipelines in our own terms */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "classes.h"
#include "util/blend.h"

static bool no(struct astro_wish *w, const char *format, ...) __attribute__((format(printf, 2, 3)));
static bool no(struct astro_wish *w, const char *format, ...) {
    va_list a;
    va_start(a, format), vsnprintf(w->why, sizeof(w->why), format, a), va_end(a);
    return false;
}

/* ---- functions ---- */

static bool source(struct astro_wish *w, struct mali_source *to, id f) {
    NSData *const air = [f bitcodeData];
    to->name = [[f name] UTF8String], to->air = [air bytes], to->size = [air length];
    return (to->name && to->air && to->size) || no(w, "the function %s has no code that this driver could compile", to->name ? to->name : "without a name");
}
static bool function(struct astro_wish *w, struct mali_source *to, id f, NSUInteger type, const char *what) {
    if (!f) return no(w, "there is no %s function", what);
    if (!source(w, to, f)) return false;
    return [f functionType] == type || no(w, "%s is not a %s function", to->name, what);
}
static bool linked(struct astro_wish *w, unsigned which, struct mali_source **keep, id list, NSArray *libraries) {
    NSArray *const open = [list functions], *const closed = [list privateFunctions];
    const NSUInteger first = [open count], all = first + [closed count];
    if ([libraries count]) return no(w, "this driver has no dynamic libraries");
    if ([[list binaryFunctions] count]) return no(w, "this driver has no function pointers, and so no compiled functions to link");
    if (!all) return true;
    if (!(*keep = calloc(all, sizeof(**keep)))) return no(w, "no memory");
    for (NSUInteger i = 0; i < all; i++) if (!source(w, &(*keep)[i], i < first ? [open objectAtIndex:i] : [closed objectAtIndex:i - first])) return false;
    w->request.linked[which] = *keep, w->request.linked_count[which] = (unsigned)all;
    return true;
}
void astro_wish_end(struct astro_wish *w) { free(w->linked[0]), free(w->linked[1]), w->linked[0] = w->linked[1] = NULL; }

/* ---- kernels ---- */

/* The translator knows Metal's numbers for formats and steps, and refuses what it can't do with an input once the kernel reads it */
static bool stage_input(struct astro_wish *w, id d) {
    struct mf_air_stage_input *const in = &w->request.stage_input.stage_input;
    for (unsigned i = 0; i < MF_AIR_MAX_STAGE_INPUTS; i++) {
        id a = [[d attributes] objectAtIndexedSubscript:i];
        const NSUInteger format = [a format], buffer = [a bufferIndex], offset = [a offset];
        if (!format) continue;
        if (buffer >= MF_AIR_MAX_STAGE_INPUTS || offset > UINT32_MAX) return no(w, "stage input %u comes from buffer %lu", i, buffer);
        id l = [[d layouts] objectAtIndexedSubscript:buffer];
        if ([l stride] > INT32_MAX) return no(w, "this driver takes the stride of a stage input's buffer from the pipeline");
        in->attr[i].format = (uint32_t)format, in->attr[i].buffer = (uint32_t)buffer, in->attr[i].offset = (uint32_t)offset;
        in->layout[buffer].stride = (uint32_t)[l stride], in->layout[buffer].step = (uint32_t)[l stepFunction], in->layout[buffer].rate = (uint32_t)[l stepRate];
    }
    in->index_buffer = (uint32_t)[d indexBufferIndex], in->index_32 = [d indexType] == 1;
    return true;
}
bool astro_wish_compute(struct astro_wish *w, id d) {
    const MTLSize size = [d requiredThreadsPerThreadgroup];
    const NSUInteger most = [d maxTotalThreadsPerThreadgroup], each[3] = {size.width, size.height, size.depth};
    if (!function(w, &w->request.kernel, [d computeFunction], MTLFunctionTypeKernel, "kernel")) return false;
    if (!linked(w, 2, &w->linked[0], [d linkedFunctions], [d preloadedLibraries])) return false;
    if (most > MALI_MOST_COMBINED) return no(w, "%lu threads in a group, and the GPU can do %u", most, MALI_MOST_COMBINED);
    w->request.max_threads = (uint16_t)most;
    for (unsigned i = 0; i < 3 && (each[0] || each[1] || each[2]); i++) {
        if (!each[i] || each[i] > MALI_MOST_COMBINED) return no(w, "groups of %lu x %lu x %lu threads are required, and the GPU can do %u", each[0], each[1], each[2], MALI_MOST_COMBINED);
        w->required[i] = w->request.required[i] = (uint16_t)each[i];
    }
    return ![d stageInputDescriptor] || stage_input(w, [d stageInputDescriptor]);
}

/* ---- drawing ---- */

static bool vertices(struct astro_wish *w, id d) {
    for (unsigned i = 0; i < 31; i++) {
        id a = [[d attributes] objectAtIndexedSubscript:i];
        const NSUInteger metal = [a format], buffer = [a bufferIndex], offset = [a offset];
        if (!metal) continue;
        const uint32_t format = metal > UINT32_MAX ? 0 : mali_vertex_format((uint32_t)metal);
        if (!format) return no(w, "attribute %u has format %lu, which this driver doesn't have", i, metal);
        if (buffer >= 31 || offset > INT32_MAX) return no(w, "attribute %u comes from buffer %lu, offset %lu", i, buffer, offset);
        id l = [[d layouts] objectAtIndexedSubscript:buffer];
        const NSUInteger stride = [l stride], step = [l stepFunction], rate = [l stepRate];
        if (stride > INT32_MAX) return no(w, "this driver takes the stride of a vertex buffer from the pipeline, and buffer %lu has none", buffer);
        if (step > 2) return no(w, "the Mali-G57 has no tessellation, and so no buffer %lu with a step for each patch", buffer);
        if (rate > UINT32_MAX) return no(w, "buffer %lu has a step rate of %lu", buffer, rate);
        w->info.attribute[i] = (struct mali_attribute){format, (uint32_t)offset, (uint8_t)buffer};
        w->info.layout[buffer] = (struct mali_layout){(uint32_t)stride, (uint32_t)rate, step == 0 ? MALI_STEP_CONSTANT : step == 1 ? MALI_STEP_VERTEX : MALI_STEP_INSTANCE};
        w->request.vertex_buffers |= 1u << buffer;
    }
    return true;
}
/* MTLBlendFactor */
static const uint8_t factors[] = {
    PIPE_BLENDFACTOR_ZERO, PIPE_BLENDFACTOR_ONE, PIPE_BLENDFACTOR_SRC_COLOR, PIPE_BLENDFACTOR_INV_SRC_COLOR, PIPE_BLENDFACTOR_SRC_ALPHA, PIPE_BLENDFACTOR_INV_SRC_ALPHA,
    PIPE_BLENDFACTOR_DST_COLOR, PIPE_BLENDFACTOR_INV_DST_COLOR, PIPE_BLENDFACTOR_DST_ALPHA, PIPE_BLENDFACTOR_INV_DST_ALPHA, PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE,
    PIPE_BLENDFACTOR_CONST_COLOR, PIPE_BLENDFACTOR_INV_CONST_COLOR, PIPE_BLENDFACTOR_CONST_ALPHA, PIPE_BLENDFACTOR_INV_CONST_ALPHA,
    PIPE_BLENDFACTOR_SRC1_COLOR, PIPE_BLENDFACTOR_INV_SRC1_COLOR, PIPE_BLENDFACTOR_SRC1_ALPHA, PIPE_BLENDFACTOR_INV_SRC1_ALPHA
};
/* MTLBlendOperation */
static const uint8_t operations[] = {PIPE_BLEND_ADD, PIPE_BLEND_SUBTRACT, PIPE_BLEND_REVERSE_SUBTRACT, PIPE_BLEND_MIN, PIPE_BLEND_MAX};

static bool target(struct astro_wish *w, unsigned i, id a) {
    const NSUInteger metal = [a pixelFormat], mask = [a writeMask];
    struct pan_blend_equation *const e = &w->request.fixed.blend[i];
    if (!metal) return true;
    const struct mali_format_info *const f = metal > UINT32_MAX ? NULL : mali_format_of((uint32_t)metal);
    if (!f || !(f->can & MALI_CAN_TARGET)) return no(w, "nothing can be drawn to color attachment %u with pixel format %lu", i, metal);
    w->color[i] = (uint32_t)metal, w->request.fixed.format[i] = f->pipe;
    e->color_mask = (mask >> 3 & 1) | (mask >> 1 & 2) | (mask << 1 & 4) | (mask << 3 & 8); /* Metal has red at the top */
    if (![a isBlendingEnabled]) return true;
    const NSUInteger by[4] = {[a sourceRGBBlendFactor], [a destinationRGBBlendFactor], [a sourceAlphaBlendFactor], [a destinationAlphaBlendFactor]};
    const NSUInteger how[2] = {[a rgbBlendOperation], [a alphaBlendOperation]};
    for (unsigned k = 0; k < 4; k++) if (by[k] >= ARRAY_SIZE(factors)) return no(w, "color attachment %u has blend factor %lu", i, by[k]);
    for (unsigned k = 0; k < 2; k++) if (how[k] >= ARRAY_SIZE(operations)) return no(w, "color attachment %u has blend operation %lu", i, how[k]);
    e->blend_enable = true;
    e->rgb_func = operations[how[0]], e->rgb_src_factor = factors[by[0]], e->rgb_dst_factor = factors[by[1]];
    /* for alpha a colour stands for its alpha, and "saturated" is 1 */
    enum pipe_blendfactor alpha[2] = {util_blendfactor_to_alpha(factors[by[2]]), util_blendfactor_to_alpha(factors[by[3]])};
    for (unsigned k = 0; k < 2; k++) if (alpha[k] == PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE) alpha[k] = PIPE_BLENDFACTOR_ONE;
    e->alpha_func = operations[how[1]], e->alpha_src_factor = alpha[0], e->alpha_dst_factor = alpha[1];
    return true;
}
static bool depth_format(struct astro_wish *w, NSUInteger metal, bool stencil, uint32_t *to) {
    const struct mali_format_info *const f = metal && metal <= UINT32_MAX ? mali_format_of((uint32_t)metal) : NULL;
    if (metal && (!f || !(f->can & MALI_CAN_TARGET) || !(stencil ? util_format_has_stencil(util_format_description(f->stencil ? f->stencil : f->pipe)) : f->depth)))
        return no(w, "pixel format %lu can't be a %s attachment", metal, stencil ? "stencil" : "depth");
    *to = (uint32_t)metal;
    return true;
}
bool astro_wish_render(struct astro_wish *w, id d) {
    struct mali_request *const q = &w->request;
    id const v = [d vertexFunction], f = [d fragmentFunction];
    w->rasterizes = [d isRasterizationEnabled];
    if (!function(w, &q->vertex, v, MTLFunctionTypeVertex, "vertex") || !linked(w, 0, &w->linked[0], [d vertexLinkedFunctions], [d vertexPreloadedLibraries])) return false;
    if ([v patchType]) return no(w, "%s comes behind a tessellator, which the Mali-G57 doesn't have", q->vertex.name);
    if (f && w->rasterizes && (!function(w, &q->fragment, f, MTLFunctionTypeFragment, "fragment") || !linked(w, 1, &w->linked[1], [d fragmentLinkedFunctions], [d fragmentPreloadedLibraries])))
        return false;
    /* what OpenGL's stand-in on Metal asks for */
    if ([d isLogicOperationEnabled] || [d isAlphaTestEnabled] || [d isTwoSideEnabled] || [d isPointCoordLowerLeft] || [d isDepthStencilWriteDisabled])
        return no(w, "this driver has none of the states that only OpenGL has");
    if ([d maxVertexAmplificationCount] > 1) return no(w, "the Mali-G57 has no vertex amplification");
    const NSUInteger samples = [d rasterSampleCount];
    if (samples > 1 && samples != 4) return no(w, "%lu samples in a pixel, and this driver has 1 and 4", samples);
    q->fixed.samples = samples > 1 ? (unsigned)samples : 1;
    q->fixed.alpha_to_coverage = [d isAlphaToCoverageEnabled], q->fixed.alpha_to_one = [d isAlphaToOneEnabled];
    for (unsigned i = 0; i < 8; i++) if (!target(w, i, [[d colorAttachments] objectAtIndexedSubscript:i])) return false;
    if (!depth_format(w, [d depthAttachmentPixelFormat], false, &w->depth) || !depth_format(w, [d stencilAttachmentPixelFormat], true, &w->stencil)) return false;
    return ![d vertexDescriptor] || vertices(w, [d vertexDescriptor]);
}
