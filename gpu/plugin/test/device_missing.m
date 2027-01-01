/* SPDX-License-Identifier: MIT */
/* What refusals.m wants to hang its methods on, for parts that are left out: for `build.sh fake` and device.sh. And the surfaces of the kernel's stand-in, of which
 * there are none on macOS */
#include "fake_g57.h"
#include "g57m_objc.h"

#ifdef __APPLE__
bool fake_surface_memory(uint32_t surface, void **at, uint64_t *bytes) { return false; }
void fake_surface_used(uint32_t surface, bool writes, bool begins) {}
#endif

#define EMPTY(name, base) \
    @interface name : base \
    @end \
    @implementation name \
    @end
#ifdef WITHOUT_resources
EMPTY(AstroG57Buffer, _MTLResource)
EMPTY(AstroG57Texture, _MTLResource)
EMPTY(AstroG57Heap, _MTLHeap)
#endif
#ifdef WITHOUT_encoders
EMPTY(AstroG57RenderEncoder, _MTLCommandEncoder)
EMPTY(AstroG57ComputeEncoder, _MTLCommandEncoder)
#endif
#ifdef WITHOUT_copies
EMPTY(AstroG57BlitEncoder, _MTLCommandEncoder)
#endif
#ifdef WITHOUT_pipelines
EMPTY(AstroG57ComputePipeline, _MTLComputePipelineState)
EMPTY(AstroG57RenderPipeline, _MTLRenderPipelineState)
#endif
