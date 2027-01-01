/* SPDX-License-Identifier: MIT */
#include "objc.h"
#include "render.h"

/* ---- the state for depth and stencil ---- */

@interface AstroG57DepthState : _MTLDepthStencilState <MTLDepthStencilStateSPI> {
    struct g57e_depth *depth;
}
@end

static void depth_gone(struct g57m_object *o) { free(o); }
static const struct g57e_face *face(MTLStencilDescriptor *d, struct g57e_face *f) {
    if (!d) return NULL;
    *f = (struct g57e_face){[d stencilCompareFunction], [d stencilFailureOperation], [d depthFailureOperation], [d depthStencilPassOperation], [d readMask], [d writeMask]};
    return f;
}
static bool reads(const struct mali_stencil *s) { return s->compare != 7 && s->compare != 0; }
static bool writes(const struct mali_stencil *s) { return s->write && (s->fail || s->depth_fail || s->pass); }

@implementation AstroG57DepthState
- (id)initWithDevice:(id)device depthStencilDescriptor:(MTLDepthStencilDescriptor *)d {
    struct g57e_face front, back;
    if (!(self = [super initWithDevice:device depthStencilDescriptor:d])) return nil;
    if (!(depth = calloc(1, sizeof(*depth)))) return [self release], nil;
    g57m_object_init(&depth->state.object, depth_gone);
    if (!g57e_depth_set(depth, [d depthCompareFunction], [d isDepthWriteEnabled], face([d frontFaceStencil], &front), face([d backFaceStencil], &back))) return [self release], nil;
    return self;
}
- (void)dealloc {
    g57m_drop(depth);
    [super dealloc];
}
- (const struct g57m_depth_state *)astroDepthState { return &depth->state; }
- (MTLResourceID)gpuResourceID { return (MTLResourceID){0}; } /* no argument buffer of ours can hold one */
- (NSUInteger)uniqueIdentifier { return (NSUInteger)depth; }
- (NSUInteger)resourceIndex { return 0; }
- (BOOL)readsDepth { return depth->state.depth.compare != 7 && depth->state.depth.compare != 0; }
- (BOOL)writesDepth { return depth->state.depth.write; }
- (BOOL)readsStencil { return reads(&depth->state.depth.front) || reads(&depth->state.depth.back); }
- (BOOL)writesStencil { return writes(&depth->state.depth.front) || writes(&depth->state.depth.back); }
@end

@interface AstroG57Device (Encoders)
@end
@implementation AstroG57Device (Encoders)
- (id)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)d { return d ? [[AstroG57DepthState alloc] initWithDevice:self depthStencilDescriptor:d] : nil; }
@end

/* ---- what a descriptor says ---- */

static struct g57e_place place(MTLRenderPassAttachmentDescriptor *a) { return (struct g57e_place){[a level], [a slice], [a depthPlane]}; }
static void attach(struct g57e_render *r, unsigned i, MTLRenderPassAttachmentDescriptor *a, const double color[4], uint32_t stencil, enum mali_resolve how) {
    if (![a texture]) return;
    g57e_render_target(r, i, astro_texture([a texture]), place(a), [a loadAction], color, stencil);
    g57e_render_resolve(r, i, astro_texture([a resolveTexture]), (struct g57e_place){[a resolveLevel], [a resolveSlice], [a resolveDepthPlane]}, how);
    g57e_render_store(r, i, [a storeAction]);
}
static void start(struct g57e_render *r, AstroG57CommandBuffer *c, MTLRenderPassDescriptor *d) {
    g57e_render_begin(r, c->commands, c->encoders++);
    if ([d renderTargetArrayLength] > 1) g57e_fail(&r->e, G57M_UNSUPPORTED, "a pass that draws to several layers at once");
    if ([d rasterizationRateMap]) g57e_fail(&r->e, G57M_UNSUPPORTED, "the Mali-G57 has no variable rasterization rate");
    for (unsigned i = 0; i < 8; i++) {
        MTLRenderPassColorAttachmentDescriptor *const a = [[d colorAttachments] objectAtIndexedSubscript:i];
        const MTLClearColor c = [a clearColor];
        attach(r, i, a, (const double[4]){c.red, c.green, c.blue, c.alpha}, 0, MALI_RESOLVE_AVERAGE);
    }
    static const enum mali_resolve HOW[] = {MALI_RESOLVE_AVERAGE, MALI_RESOLVE_MIN, MALI_RESOLVE_MAX}; /* of depth and stencil the first is sample 0 */
    MTLRenderPassDepthAttachmentDescriptor *const z = [d depthAttachment];
    MTLRenderPassStencilAttachmentDescriptor *const s = [d stencilAttachment];
    const NSUInteger how = [z depthResolveFilter] <= MTLMultisampleDepthResolveFilterMax ? [z depthResolveFilter] : 0;
    attach(r, G57E_DEPTH, z, (const double[4]){[z clearDepth]}, 0, HOW[how]);
    attach(r, G57E_STENCIL, s, (const double[4]){0}, [s clearStencil], MALI_RESOLVE_AVERAGE);
    /* the stencil of the sample whose depth was taken is only known if that is always sample 0 */
    if ([s texture] && [s resolveTexture] && [s stencilResolveFilter] && how) g57e_fail(&r->e, G57M_UNSUPPORTED, "the stencil of the nearest or farthest sample");
    MTLSamplePosition at[16];
    const NSUInteger n = [d getSamplePositions:NULL count:0];
    float to[16][2] = {{0}};
    if (n && n <= 16 && [d getSamplePositions:at count:n] == n) {
        for (NSUInteger i = 0; i < n; i++) to[i][0] = at[i].x, to[i][1] = at[i].y;
    }
    g57e_render_samples(r, [d defaultRasterSampleCount], to, n);
    struct g57m_resource *const v = [[d visibilityResultBuffer] astroResource];
    if (v && !g57m_commands_bind(c->commands, v)) r->e.failed = true;
    r->visibility = v, r->adds = [d visibilityResultType] == MTLVisibilityResultTypeAccumulate;
    g57e_render_start(r, [d renderTargetWidth], [d renderTargetHeight]);
}

/* ---- the encoder ---- */

@interface AstroG57RenderEncoder : _MTLCommandEncoder <MTLRenderCommandEncoderSPI> {
    struct g57e_render render;
    bool ended;
}
- (id)initWithCommandBuffer:(id)b pass:(id)d of:(struct g57e_render *)whole;
@end
@implementation AstroG57RenderEncoder

/* 'whole': one of several encoders for that pass. Otherwise it has a pass of its own, 'd' */
- (id)initWithCommandBuffer:(id)b pass:(id)d of:(struct g57e_render *)whole {
    if (!(self = [super initWithCommandBuffer:b])) return nil;
    if (whole) g57e_render_join(&render, whole);
    else start(&render, b, d);
    return self;
}
- (void)endEncoding {
    if (!ended) ended = true, g57e_render_end(&render);
    [super endEncoding];
}
- (void)dealloc {
    if (render.e.commands && !ended) g57e_render_end(&render); /* the base has complained already */
    [super dealloc];
}
- (BOOL)isMemorylessRender { return NO; }

ASTRO_BINDING_CALLS(Vertex, &render.e, &render.bound[G57E_VERTEX])
ASTRO_BINDING_CALLS(Fragment, &render.e, &render.bound[G57E_FRAGMENT])
- (void)setFragmentTexture:(id)t atTextureIndex:(NSUInteger)i samplerState:(id)s atSamplerIndex:(NSUInteger)k {
    g57e_bind_texture(&render.e, &render.bound[G57E_FRAGMENT], i, astro_texture(t)), g57e_bind_sampler(&render.e, &render.bound[G57E_FRAGMENT], k, [s astroSampler]);
}

- (void)setRenderPipelineState:(id)p { g57e_render_pipeline(&render, [p astroRenderPipeline]); }
- (void)setDepthStencilState:(id)s {
    const struct g57m_depth_state *const now = [s astroDepthState];
    if (now && !g57m_commands_bind(render.e.commands, (void *)now)) render.e.failed = true;
    render.draw.depth = g57e_depth_for(now, render.there >> G57E_DEPTH & 1, render.there >> G57E_STENCIL & 1);
}
- (void)setViewport:(MTLViewport)v { g57e_viewport(render.draw.viewport, (const double[6]){v.originX, v.originY, v.width, v.height, v.znear, v.zfar}); }
- (void)setViewports:(const MTLViewport *)v count:(NSUInteger)n { if (n) [self setViewport:v[0]]; } /* no function of ours can choose another one */
- (void)setScissorRect:(MTLScissorRect)s { g57e_render_scissor(&render, (const uint64_t[4]){s.x, s.y, s.width, s.height}); }
- (void)setScissorRects:(const MTLScissorRect *)s count:(NSUInteger)n { if (n) [self setScissorRect:s[0]]; }
- (void)setCullMode:(NSUInteger)m { render.draw.cull_front = m == MTLCullModeFront, render.draw.cull_back = m == MTLCullModeBack; }
- (void)setFrontFacingWinding:(NSUInteger)w { render.draw.front_counterclockwise = w == MTLWindingCounterClockwise; }
- (void)setTriangleFillMode:(NSUInteger)m { render.draw.lines = m == MTLTriangleFillModeLines; }
- (void)setDepthClipMode:(NSUInteger)m { render.draw.clamp_depth = m == MTLDepthClipModeClamp; }
- (void)setDepthClipModeSPI:(NSUInteger)m { [self setDepthClipMode:m]; }
- (void)setDepthBias:(float)b slopeScale:(float)s clamp:(float)c { render.draw.bias = b, render.draw.bias_slope = s, render.draw.bias_clamp = c; }
- (void)setBlendColorRed:(float)red green:(float)green blue:(float)blue alpha:(float)alpha {
    render.draw.blend_constant[0] = red, render.draw.blend_constant[1] = green, render.draw.blend_constant[2] = blue, render.draw.blend_constant[3] = alpha;
}
- (void)setStencilReferenceValue:(uint32_t)v { render.draw.reference[0] = render.draw.reference[1] = (uint8_t)v; }
- (void)setStencilFrontReferenceValue:(uint32_t)f backReferenceValue:(uint32_t)b { render.draw.reference[0] = (uint8_t)f, render.draw.reference[1] = (uint8_t)b; }
- (void)setVisibilityResultMode:(NSUInteger)m offset:(NSUInteger)o { g57e_render_visibility(&render, m, o); }

- (void)setColorStoreAction:(NSUInteger)a atIndex:(NSUInteger)i { if (i < G57E_DEPTH) g57e_render_store(&render, (unsigned)i, a); }
- (void)setDepthStoreAction:(NSUInteger)a { g57e_render_store(&render, G57E_DEPTH, a); }
- (void)setStencilStoreAction:(NSUInteger)a { g57e_render_store(&render, G57E_STENCIL, a); }
/* Where the samples are is always the program's own business: they are all stored */
- (void)setColorStoreActionOptions:(NSUInteger)o atIndex:(NSUInteger)i {}
- (void)setDepthStoreActionOptions:(NSUInteger)o {}
- (void)setStencilStoreActionOptions:(NSUInteger)o {}

/* ---- draws ---- */

- (void)drawPrimitives:(NSUInteger)mode vertexStart:(NSUInteger)first vertexCount:(NSUInteger)n instanceCount:(NSUInteger)instances baseInstance:(NSUInteger)instance {
    g57e_render_draw(&render, &(struct g57e_vertices){.mode = mode, .count = n, .first = first, .instances = instances, .first_instance = instance});
}
- (void)drawPrimitives:(NSUInteger)mode vertexStart:(NSUInteger)first vertexCount:(NSUInteger)n instanceCount:(NSUInteger)instances {
    g57e_render_draw(&render, &(struct g57e_vertices){.mode = mode, .count = n, .first = first, .instances = instances});
}
- (void)drawPrimitives:(NSUInteger)mode vertexStart:(NSUInteger)first vertexCount:(NSUInteger)n {
    g57e_render_draw(&render, &(struct g57e_vertices){.mode = mode, .count = n, .first = first, .instances = 1});
}
- (void)drawPrimitives:(NSUInteger)mode indirectBuffer:(id)b indirectBufferOffset:(NSUInteger)o {
    g57e_render_draw(&render, &(struct g57e_vertices){.mode = mode, .indirect = [b astroResource], .indirect_offset = o});
}
- (void)drawIndexedPrimitives:(NSUInteger)mode indexCount:(NSUInteger)n indexType:(NSUInteger)t indexBuffer:(id)b indexBufferOffset:(NSUInteger)o instanceCount:(NSUInteger)instances
                   baseVertex:(NSInteger)vertex baseInstance:(NSUInteger)instance {
    g57e_render_draw(&render, &(struct g57e_vertices){.mode = mode, .count = n, .first = (uint64_t)vertex, .instances = instances, .first_instance = instance, .indexed = true,
                                                  .index = [b astroResource], .index_type = t, .index_offset = o});
}
- (void)drawIndexedPrimitives:(NSUInteger)mode indexCount:(NSUInteger)n indexType:(NSUInteger)t indexBuffer:(id)b indexBufferOffset:(NSUInteger)o instanceCount:(NSUInteger)instances {
    [self drawIndexedPrimitives:mode indexCount:n indexType:t indexBuffer:b indexBufferOffset:o instanceCount:instances baseVertex:0 baseInstance:0];
}
- (void)drawIndexedPrimitives:(NSUInteger)mode indexCount:(NSUInteger)n indexType:(NSUInteger)t indexBuffer:(id)b indexBufferOffset:(NSUInteger)o {
    [self drawIndexedPrimitives:mode indexCount:n indexType:t indexBuffer:b indexBufferOffset:o instanceCount:1 baseVertex:0 baseInstance:0];
}
- (void)drawIndexedPrimitives:(NSUInteger)mode indexType:(NSUInteger)t indexBuffer:(id)b indexBufferOffset:(NSUInteger)o indirectBuffer:(id)i indirectBufferOffset:(NSUInteger)p {
    g57e_render_draw(&render, &(struct g57e_vertices){.mode = mode, .indexed = true, .index = [b astroResource], .index_type = t, .index_offset = o, .indirect = [i astroResource], .indirect_offset = p});
}

/* ---- order ---- */

/* The pixels of a pass come after all its vertices anyway. What vertex functions have to wait for is a job, or the pixels of what was drawn: then the pass is cut */
- (void)memoryBarrierWithScope:(NSUInteger)scope afterStages:(NSUInteger)after beforeStages:(NSUInteger)before {
    if (after & MTLRenderStageFragment) g57e_render_barrier(&render, true);
    else if (before & MTLRenderStageVertex) g57e_render_barrier(&render, false);
}
- (void)memoryBarrierWithResources:(const id *)o count:(NSUInteger)n afterStages:(NSUInteger)after beforeStages:(NSUInteger)before {
    [self memoryBarrierWithScope:0 afterStages:after beforeStages:before];
}
- (void)updateFence:(id)f afterStages:(NSUInteger)s { g57e_fence(&render.e, [f astroFence], true); }
- (void)waitForFence:(id)f beforeStages:(NSUInteger)s { g57e_fence(&render.e, [f astroFence], false); }
- (void)useResource:(id)o usage:(NSUInteger)u { astro_use_resource(&render.e, o, u); }
- (void)useResource:(id)o usage:(NSUInteger)u stages:(NSUInteger)s { astro_use_resource(&render.e, o, u); }
- (void)useResources:(const id *)o count:(NSUInteger)n usage:(NSUInteger)u { for (NSUInteger i = 0; i < n; i++) astro_use_resource(&render.e, o[i], u); }
- (void)useResources:(const id *)o count:(NSUInteger)n usage:(NSUInteger)u stages:(NSUInteger)s { [self useResources:o count:n usage:u]; }
- (void)useHeap:(id)h { astro_use_heap(&render.e, h); }
- (void)useHeap:(id)h stages:(NSUInteger)s { astro_use_heap(&render.e, h); }
- (void)useHeaps:(const id *)h count:(NSUInteger)n { for (NSUInteger i = 0; i < n; i++) astro_use_heap(&render.e, h[i]); }
- (void)useHeaps:(const id *)h count:(NSUInteger)n stages:(NSUInteger)s { [self useHeaps:h count:n]; }
- (void)useResidencySet:(id)s { astro_use_set(&render.e, s); }
- (void)useResidencySets:(const id *)s count:(NSUInteger)n { for (NSUInteger i = 0; i < n; i++) astro_use_set(&render.e, s[i]); }
@end

/* ---- several encoders for one pass ---- */

@interface AstroG57ParallelEncoder : _MTLParallelRenderCommandEncoder <MTLParallelRenderCommandEncoderSPI> {
    struct g57e_render render; /* has the targets and draws nothing itself */
    AstroG57CommandBuffer *buffer; /* the base keeps it */
    bool ended;
}
@end
@implementation AstroG57ParallelEncoder
- (id)initWithCommandBuffer:(id)b renderPassDescriptor:(id)d {
    if (!(self = [super initWithCommandBuffer:b renderPassDescriptor:d])) return nil;
    buffer = b;
    start(&render, b, d), g57e_render_share(&render);
    return self;
}
- (void)endEncoding {
    if (!ended) ended = true, g57e_render_end(&render);
    [super endEncoding];
}
- (void)dealloc {
    if (render.e.commands && !ended) g57e_render_end(&render);
    [super dealloc];
}
- (id)renderCommandEncoder { return ended ? nil : [[[AstroG57RenderEncoder alloc] initWithCommandBuffer:buffer pass:nil of:&render] autorelease]; }
- (BOOL)isMemorylessRender { return NO; }
- (void)insertSplit { g57e_fail(&render.e, G57M_UNSUPPORTED, "a pass can't be split by hand"); }
- (void)barrierAfterQueueStages:(NSUInteger)a beforeStages:(NSUInteger)b { g57e_fail(&render.e, G57M_UNSUPPORTED, "barriers between encoders by stages are Metal 4's"); }
- (void)setColorStoreAction:(NSUInteger)a atIndex:(NSUInteger)i { if (i < G57E_DEPTH) g57e_render_store(&render, (unsigned)i, a); }
- (void)setDepthStoreAction:(NSUInteger)a { g57e_render_store(&render, G57E_DEPTH, a); }
- (void)setStencilStoreAction:(NSUInteger)a { g57e_render_store(&render, G57E_STENCIL, a); }
- (void)setColorStoreActionOptions:(NSUInteger)o atIndex:(NSUInteger)i {}
- (void)setDepthStoreActionOptions:(NSUInteger)o {}
- (void)setStencilStoreActionOptions:(NSUInteger)o {}
- (BOOL)separateCommits { return NO; }
- (void)setSeparateCommits:(BOOL)y {} /* a hint. There is one command buffer */
@end

@interface AstroG57CommandBuffer (Render)
@end
@implementation AstroG57CommandBuffer (Render)
- (id)renderCommandEncoderWithDescriptor:(id)d { return d ? [[[AstroG57RenderEncoder alloc] initWithCommandBuffer:self pass:d of:NULL] autorelease] : nil; }
- (id)parallelRenderCommandEncoderWithDescriptor:(id)d { return d ? [[[AstroG57ParallelEncoder alloc] initWithCommandBuffer:self renderPassDescriptor:d] autorelease] : nil; }
@end
