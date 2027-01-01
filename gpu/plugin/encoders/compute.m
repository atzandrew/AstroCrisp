/* SPDX-License-Identifier: MIT */
#include "objc.h"

@interface AstroG57ComputeEncoder : _MTLCommandEncoder <MTLComputeCommandEncoderSPI> {
    struct g57e_encoder e;
    struct g57e_bound bound;
    const struct g57m_compute_pipeline *pipeline;
    struct mali_compute dispatch;
    bool ended;
}
- (id)initWithCommandBuffer:(id)b concurrent:(bool)concurrent;
@end

static bool fits(const MTLSize *s, uint32_t to[3]) {
    to[0] = (uint32_t)s->width, to[1] = (uint32_t)s->height, to[2] = (uint32_t)s->depth;
    return s->width <= UINT32_MAX && s->height <= UINT32_MAX && s->depth <= UINT32_MAX;
}

@implementation AstroG57ComputeEncoder

- (id)initWithCommandBuffer:(id)b concurrent:(bool)concurrent {
    if (!(self = [super initWithCommandBuffer:b])) return nil;
    AstroG57CommandBuffer *const c = b;
    g57e_begin(&e, c->commands, c->encoders++, concurrent);
    g57e_bound_init(&bound);
    dispatch.words = bound.words;
    return self;
}
- (void)endEncoding {
    if (!ended) ended = true, g57e_end(&e);
    [super endEncoding];
}
- (void)dealloc {
    if (!ended) g57e_end(&e); /* the base has complained already */
    [super dealloc];
}
- (NSUInteger)dispatchType { return e.concurrent ? MTLDispatchTypeConcurrent : MTLDispatchTypeSerial; }

ASTRO_BINDING_CALLS(, &e, &bound)

- (void)setComputePipelineState:(id)p {
    const struct g57m_compute_pipeline *const now = [p astroComputePipeline];
    if (!now || now == pipeline) return;
    if (!g57m_commands_bind(e.commands, (void *)now)) e.failed = true;
    g57e_bound_function(&bound, pipeline ? &pipeline->slots : NULL, &now->slots);
    pipeline = now;
}
- (void)setThreadgroupMemoryLength:(NSUInteger)n atIndex:(NSUInteger)i {
    enum { MOST = 1 << 20 }; /* far above what the device says it has */
    if (i >= 31) return;
    if (n > MOST) g57e_fail(&e, G57M_INVALID, "more threadgroup memory than there is");
    else dispatch.threadgroup[i] = (uint32_t)n;
}
/* Kernels fetch their stage input themselves, by their place in the grid and where the region begins. How large it is doesn't matter then */
- (void)setStageInRegion:(MTLRegion)r {
    uint32_t origin[3];
    if (fits(&(MTLSize){r.origin.x, r.origin.y, r.origin.z}, origin)) g57e_bind_origin(&e, &bound, origin, NULL, 0);
    else g57e_fail(&e, G57M_INVALID, "a stage input region that begins too far away");
}
- (void)setStageInRegionWithIndirectBuffer:(id)b indirectBufferOffset:(NSUInteger)o {
    struct g57m_resource *const r = [b astroResource];
    if (!r || o > r->bytes || r->bytes - o < 24 || o % 4) g57e_fail(&e, G57M_INVALID, "a stage input region without its six numbers");
    else g57e_bind_origin(&e, &bound, NULL, r, o);
}

/* ---- dispatches ---- */

- (bool)group:(MTLSize)s {
    if (!g57e_good(&e)) return false;
    const char *wrong = NULL;
    if (!pipeline) wrong = "a dispatch without a pipeline";
    else if (!fits(&s, dispatch.group) || (s.width && s.height && s.depth && (s.width > pipeline->max_threads || s.height > pipeline->max_threads || s.depth > pipeline->max_threads ||
                                           s.width * s.height * s.depth > pipeline->max_threads)))
        wrong = "more threads in a group than the kernel can have";
    else if (pipeline->required[0] && (s.width != pipeline->required[0] || s.height != pipeline->required[1] || s.depth != pipeline->required[2]))
        wrong = "groups of another size than the kernel requires";
    if (wrong) g57e_fail(&e, G57M_INVALID, wrong);
    return !wrong;
}
- (void)record {
    g57e_bound_use(&e, &bound, &pipeline->slots);
    g57e_dispatch(&e, pipeline, &dispatch);
    dispatch.grid = NULL, dispatch.indirect = 0;
}
- (void)dispatchThreadgroups:(MTLSize)n threadsPerThreadgroup:(MTLSize)group {
    if (![self group:group]) return;
    if (fits(&n, dispatch.groups)) [self record];
    else g57e_fail(&e, G57M_INVALID, "too many groups");
}
- (void)dispatchThreads:(MTLSize)n threadsPerThreadgroup:(MTLSize)group {
    uint32_t grid[3];
    if (![self group:group]) return;
    if (fits(&n, grid)) dispatch.grid = grid, [self record];
    else g57e_fail(&e, G57M_INVALID, "too many threads");
}
- (void)dispatchThreadgroupsWithIndirectBuffer:(id)b indirectBufferOffset:(NSUInteger)o threadsPerThreadgroup:(MTLSize)group {
    struct g57m_resource *const r = [b astroResource];
    if (![self group:group]) return;
    if (!r || o > r->bytes || r->bytes - o < 12 || o % 4) {
        g57e_fail(&e, G57M_INVALID, "an indirect dispatch without its three numbers");
        return;
    }
    if (!g57m_commands_bind(e.commands, r)) e.failed = true;
    g57e_use(&e, r, G57_READS, o, 12, false);
    dispatch.indirect = r->gpu + o;
    [self record];
}

/* ---- order ---- */

- (void)memoryBarrierWithScope:(NSUInteger)scope { (void)scope, g57e_barrier(&e); }
- (void)memoryBarrierWithResources:(const id *)r count:(NSUInteger)n { (void)r, (void)n, g57e_barrier(&e); }
- (void)updateFence:(id)f { g57e_fence(&e, [f astroFence], true); }
- (void)waitForFence:(id)f { g57e_fence(&e, [f astroFence], false); }
- (void)useResource:(id)r usage:(NSUInteger)usage { astro_use_resource(&e, r, usage); }
- (void)useResources:(const id *)r count:(NSUInteger)n usage:(NSUInteger)usage { for (NSUInteger i = 0; i < n; i++) astro_use_resource(&e, r[i], usage); }
- (void)useHeap:(id)h { astro_use_heap(&e, h); }
- (void)useHeaps:(const id *)h count:(NSUInteger)n { for (NSUInteger i = 0; i < n; i++) astro_use_heap(&e, h[i]); }
- (void)useResidencySet:(id)s { astro_use_set(&e, s); }
- (void)useResidencySets:(const id *)s count:(NSUInteger)n { for (NSUInteger i = 0; i < n; i++) astro_use_set(&e, s[i]); }
@end

@interface AstroG57CommandBuffer (Encoders)
- (id)computeCommandEncoderWithDispatchType:(NSUInteger)t;
@end
@implementation AstroG57CommandBuffer (Encoders)
- (id)computeCommandEncoder { return [self computeCommandEncoderWithDispatchType:MTLDispatchTypeSerial]; }
- (id)computeCommandEncoderWithDispatchType:(NSUInteger)t { return [[[AstroG57ComputeEncoder alloc] initWithCommandBuffer:self concurrent:t == MTLDispatchTypeConcurrent] autorelease]; }
- (id)computeCommandEncoderWithDescriptor:(id)d { return [self computeCommandEncoderWithDispatchType:[(MTLComputePassDescriptor *)d dispatchType]]; } /* its counters: there are none */
@end
