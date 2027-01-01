/* SPDX-License-Identifier: MIT */
#include "classes.h"

@implementation AstroG57ComputePipeline
- (id)initWithDevice:(id)d descriptor:(id)e pipeline:(struct g57m_compute_pipeline *)p {
    if (!(self = [super initWithDevice:d pipelineStateDescriptor:e])) return g57m_drop(p), nil;
    pipeline = p, progress = [e forwardProgressUsage];
    return self;
}
- (void)dealloc { g57m_drop(pipeline), [super dealloc]; }
- (const struct g57m_compute_pipeline *)astroComputePipeline { return pipeline; }
- (NSUInteger)maxTotalThreadsPerThreadgroup { return pipeline->max_threads; }
- (NSUInteger)threadExecutionWidth { return 16; }
- (NSUInteger)staticThreadgroupMemoryLength { return pipeline->threadgroup_bytes; }
- (NSInteger)forwardProgressUsage { return progress; }
- (NSUInteger)allocatedSize { return pipeline->code.bytes + pipeline->descriptors.bytes; }
@end

@implementation AstroG57RenderPipeline
- (id)initWithDevice:(id)d descriptor:(id)e pipeline:(struct g57m_render_pipeline *)p {
    if (!(self = [super initWithDevice:d pipelineStateDescriptor:e])) return g57m_drop(p), nil;
    pipeline = p;
    return self;
}
- (void)dealloc { g57m_drop(pipeline), [super dealloc]; }
- (const struct g57m_render_pipeline *)astroRenderPipeline { return pipeline; }
- (NSUInteger)allocatedSize { return pipeline->code.bytes + pipeline->descriptors.bytes; }
@end
