/* SPDX-License-Identifier: MIT */
/* The Objective-C side of pipelines/ */
#pragma once
#include "../g57m_objc.h"
#include "../spi/pipelines.h"
#include "pipelines.h"

/* Both take the reference to 'p', also when they give nil */
@interface AstroG57ComputePipeline : _MTLComputePipelineState <MTLComputePipelineStateSPI> {
    struct g57m_compute_pipeline *pipeline;
    NSInteger progress;
}
- (id)initWithDevice:(id)d descriptor:(id)e pipeline:(struct g57m_compute_pipeline *)p;
@end
@interface AstroG57RenderPipeline : _MTLRenderPipelineState <MTLRenderPipelineStateSPI> {
    struct g57m_render_pipeline *pipeline;
}
- (id)initWithDevice:(id)d descriptor:(id)e pipeline:(struct g57m_render_pipeline *)p;
@end

/* Stands behind -[device compiler]. Metal's own device class turns all its calls that make pipelines into two of a compiler, and asks it for the reflection of a
 * function when somebody wants an argument encoder. So nothing of the device has to be answered a second time */
@interface AstroG57Compiler : NSObject
- (id)initWithDevice:(id)d;
@end

/* describe.m: what a descriptor says, in our terms. What is refused: false, and a text. Pointers go into the descriptor and the pool around the call */
struct astro_wish {
    bool draws;
    struct mali_request request;
    struct mali_pipeline_info info; /* of drawing. Its attributes and layouts */
    uint32_t color[8], depth, stencil;
    bool rasterizes;
    uint32_t required[3];           /* of a kernel */
    struct mali_source *linked[2];  /* to be freed */
    char why[400];
};
bool astro_wish_compute(struct astro_wish *w, id descriptor);
bool astro_wish_render(struct astro_wish *w, id descriptor);
void astro_wish_end(struct astro_wish *w);
