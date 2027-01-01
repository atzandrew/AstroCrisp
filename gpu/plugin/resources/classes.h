/* SPDX-License-Identifier: MIT */
/* The classes of resources/ */
#pragma once
#include "../g57m_objc.h"
#include "../spi/resources.h"
#include "objects.h"

/* What a program asks for and can't have gives nil or nothing, and a line that says why, as Metal has no other place for it */
void astro_refuse(const char *what, const char *why);
/* Options to a place. False: there is no such memory */
bool astro_want(struct g57m_want *w, NSUInteger options);

/* What buffers and textures have in common */
@interface AstroG57Resource : _MTLResource {
@public
    id device, heap;                /* retained */
    struct g57m_resource *resource; /* its one reference */
    struct g57m_from *from;         /* in it */
    NSUInteger options;             /* as the program gave them */
    int process;
}
- (id)initWithDevice:(id)d heap:(id)h options:(NSUInteger)o resource:(struct g57m_resource *)r from:(struct g57m_from *)f; /* takes the reference, also if it fails */
@end

@interface AstroG57Buffer : AstroG57Resource <MTLBufferSPI> {
@public
    IOSurfaceRef surface; /* retained */
}
@end
@interface AstroG57Texture : AstroG57Resource <MTLTextureSPI> {
@public
    struct g57m_look look;
    AstroG57Texture *parent; /* retained, and the next two */
    AstroG57Buffer *buffer;
    IOSurfaceRef surface;
    NSUInteger plane, buffer_offset, buffer_row, first_level, first_slice;
    bool optimized, shared; /* shared: Metal made the surface for it */
}
@end
@interface AstroG57Heap : _MTLHeap <MTLHeapSPI> {
@public
    id device;
    struct g57m_heap *heap;
    NSUInteger given;
}
@end
@interface AstroG57Sampler : _MTLSamplerState {
    struct g57m_sampler *sampler;
}
@end
@interface AstroG57ResidencySet : _MTLObjectWithLabel <MTLResidencySetSPI>
@end
@interface AstroG57ArgumentLayout : _MTLIndirectArgumentBufferLayout
@end
@interface AstroG57ArgumentEncoder : _MTLIndirectArgumentEncoder
@end

/* A new object over a C struct, whose reference it takes; nil for NULL. 'heap' is the one it lies in, or nil */
id astro_buffer(id device, id heap, NSUInteger options, struct g57m_buffer *b);
/* A texture as the descriptor says, in the device or where 'w' says. 0 for 'row_bytes': laid out as is best */
AstroG57Texture *astro_texture_make(id device, id heap, id descriptor, const struct g57m_want *w, uint64_t row_bytes);
