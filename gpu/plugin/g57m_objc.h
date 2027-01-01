/* SPDX-License-Identifier: MIT */
/* The plug-in's classes, as far as the parts see each other's. Each has one owner. What a part adds to somebody else's class (the device's makers of textures, the
 * command buffer's makers of encoders) is a category in the part's own file, so no file has two owners.
 *
 * All names begin with AstroG57: a program may have other plug-ins loaded. Memory is counted by hand (no ARC). Methods that Metal demands and that the hardware or
 * this version does not offer are in refusals.m and answer with nil, NO, and an error where there is one; no method of theirs is silently missing. */
#pragma once
#include "g57m.h"
#include "metal_spi.h"

struct g57m_compute_pipeline; struct g57m_render_pipeline; struct g57m_depth_state;

/* device.m. Categories: Commands, Resources, Encoders, Pipelines, Refusals */
@interface AstroG57Device : _MTLDevice {
@public
    struct g57m_device g57;
}
@end
static inline struct g57m_device *astro_device(id device) { return &((AstroG57Device *)device)->g57; }

/* What every resource of ours answers; the other parts ask nothing else of them. Of a texture it is the beginning of a struct g57m_texture. NULL for nil, as with
 * every method below */
@interface NSObject (AstroG57)
- (struct g57m_resource *)astroResource; /* resources/: AstroG57Buffer, AstroG57Texture, AstroG57Heap */
- (struct g57m_sampler *)astroSampler;   /* resources/: AstroG57Sampler */
- (struct g57m_list *)astroList;         /* resources/: AstroG57ResidencySet. With a reference for the caller */
- (struct g57m_commands *)astroCommands; /* commands/: AstroG57CommandBuffer */
- (struct g57m_fence *)astroFence;       /* commands/: AstroG57Fence */
- (const struct g57m_compute_pipeline *)astroComputePipeline; /* pipelines/ */
- (const struct g57m_render_pipeline *)astroRenderPipeline;
- (const struct g57m_depth_state *)astroDepthState;           /* encoders/ */
@end
static inline struct g57m_texture *astro_texture(id texture) { return (struct g57m_texture *)[texture astroResource]; }

/* commands/. Categories: Encoders (render, compute, parallel), Copies (blit) */
@interface AstroG57CommandBuffer : _MTLCommandBuffer {
@public
    struct g57m_commands *commands;
    uint32_t encoders; /* made so far: the number for g57m_unit.encoder */
}
- (id)device; /* the base class has none */
@end

/* errors.m (commands/): the texts are ours. 'code' of MTLCommandBufferErrorDomain or MTLLibraryErrorDomain */
NSError *astro_command_error(NSInteger code, const char *text);
NSError *astro_library_error(NSInteger code, const char *text);
