/* SPDX-License-Identifier: MIT */
/* Samplers, and argument buffers. Metal works out which struct an argument buffer has (from a shader, or from a program's descriptors) and where its members are;
 * here it is only looked up where an index is. Each resource takes 8 bytes: a buffer its address, a texture or sampler its handle. */
#include <stdlib.h>

#include "classes.h"

@implementation AstroG57Sampler
- (id)initWithDevice:(id)d samplerDescriptor:(id)s {
    const struct mali_sampler want = {
        .min_linear = [s minFilter] == 1, .mag_linear = [s magFilter] == 1, .mip = (uint8_t)[s mipFilter], .border = (uint8_t)[s borderColor], .compare = (uint8_t)[s compareFunction],
        .address = {(uint8_t)[s sAddressMode], (uint8_t)[s tAddressMode], (uint8_t)[s rAddressMode]}, .normalized = [s normalizedCoordinates],
        .anisotropy = (uint8_t)[s maxAnisotropy], .lod_min = [s lodMinClamp], .lod_max = [s lodMaxClamp]};
    if (!(self = [super initWithDevice:d samplerDescriptor:s])) return nil;
    if (!(sampler = g57m_sampler_make(astro_device(d), &want))) return astro_refuse("a sampler", "there are too many different ones, or there is no memory"), [self release], nil;
    return self;
}
- (void)dealloc { g57m_drop(sampler), [super dealloc]; }
- (struct g57m_sampler *)astroSampler { return sampler; }
- (MTLResourceID)gpuResourceID { return (MTLResourceID){sampler->handle}; }
- (uint64_t)gpuHandle { return sampler->handle; }
@end

/* ---- where an index is ---- */

struct slot { uint64_t index, offset, count, index_stride, stride; uint32_t type; }; /* 'count' times the same */
@interface AstroG57ArgumentLayout () {
@public
    struct slot *slot;
    uint32_t slots, room;
    uint64_t length, align;
}
@end

/* Bytes and alignment of a MTLDataType that is no struct or array */
static void data_size(NSUInteger type, uint64_t *bytes, uint64_t *align) {
    static const uint8_t count[4] = {1, 2, 4, 4}; /* three take as much as four */
    uint64_t scalar = 8, n = 1, columns = 1; /* resources, and whatever else is an address or a handle */
    if (type >= 3 && type <= 28) { /* float and half, each with its vectors and then its matrices, 2x2 to 4x4 */
        const NSUInteger t = (type - 3) % 13;
        scalar = type <= 15 ? 4 : 2;
        if (t < 4) n = count[t]; else columns = 2 + (t - 4) / 3, n = (t - 4) % 3 ? 4 : 2;
    } else if (type >= 29 && type <= 36) scalar = 4, n = count[(type - 29) % 4]; /* int, uint */
    else if (type >= 37 && type <= 44) scalar = 2, n = count[(type - 37) % 4];   /* short, ushort */
    else if (type >= 45 && type <= 56) scalar = 1, n = count[(type - 45) % 4];   /* char, uchar, bool */
    else if (type >= 81 && type <= 88) scalar = 8, n = count[(type - 81) % 4];   /* long, ulong */
    else if (type >= 121 && type <= 124) scalar = 2, n = count[type - 121];      /* bfloat */
    else if (type >= 62 && type <= 77) { /* r8unorm and the other packed pixels, to rgb9e5 */
        static const uint8_t whole[16] = {1, 1, 2, 2, 2, 2, 4, 4, 4, 4, 4, 8, 8, 4, 4, 4}, one[16] = {1, 1, 2, 2, 1, 1, 2, 2, 1, 1, 1, 2, 2, 4, 4, 4};
        *bytes = whole[type - 62], *align = one[type - 62];
        return;
    }
    *align = scalar * n, *bytes = *align * columns;
}
/* Lists what is in it. False: no memory */
struct walk { AstroG57ArgumentLayout *to; uint64_t end, align; };
static bool walk_type(struct walk *w, NSUInteger type, id of_struct, id of_array, uint64_t offset, uint64_t index);
static bool walk_slot(struct walk *w, NSUInteger type, uint64_t offset, uint64_t index, uint64_t count, uint64_t index_stride, uint64_t stride) {
    AstroG57ArgumentLayout *const l = w->to;
    uint64_t bytes, align;
    data_size(type, &bytes, &align);
    if (count && offset + (count - 1) * stride + bytes > w->end) w->end = offset + (count - 1) * stride + bytes;
    if (align > w->align) w->align = align;
    if (l->slots == l->room) {
        const uint32_t room = l->room ? 2 * l->room : 16;
        struct slot *const n = realloc(l->slot, room * sizeof(*n));
        if (!n) return false;
        l->slot = n, l->room = room;
    }
    l->slot[l->slots++] = (struct slot){index, offset, count, index_stride, stride, (uint32_t)type};
    return true;
}
static bool walk_struct(struct walk *w, id type, uint64_t offset, uint64_t index) {
    NSArray *const members = [type members];
    for (NSUInteger i = 0; i < [members count]; i++) {
        const id m = [members objectAtIndex:i];
        const NSUInteger t = [m dataType];
        if (!walk_type(w, t, t == MTLDataTypeStruct ? [m structType] : nil, t == MTLDataTypeArray ? [m arrayType] : nil, offset + [m offset], index + [m argumentIndex])) return false;
    }
    return true;
}
static bool walk_type(struct walk *w, NSUInteger type, id of_struct, id a, uint64_t offset, uint64_t index) {
    if (type == MTLDataTypeStruct) return walk_struct(w, of_struct, offset, index);
    if (type != MTLDataTypeArray) return walk_slot(w, type, offset, index, 1, 1, 0);
    const NSUInteger element = [a elementType], n = [a arrayLength], stride = [a stride], index_stride = [a argumentIndexStride];
    if (element != MTLDataTypeStruct && element != MTLDataTypeArray) return walk_slot(w, element, offset, index, n, index_stride, stride);
    for (NSUInteger i = 0; i < n; i++)
        if (!walk_type(w, element, element == MTLDataTypeStruct ? [a elementStructType] : nil, element == MTLDataTypeArray ? [a elementArrayType] : nil, offset + i * stride,
                       index + i * index_stride)) return false;
    if (offset + n * stride > w->end) w->end = offset + n * stride;
    return true;
}

@implementation AstroG57ArgumentLayout
- (void)setStructType:(id)t withDevice:(id)d {
    struct walk w = {.to = self, .align = 1};
    [super setStructType:t withDevice:d]; /* it makes the layouts of argument buffers that this one points to */
    slots = 0;
    if (!walk_struct(&w, t, 0, 0)) slots = 0, astro_refuse("an argument buffer", "no memory");
    align = w.align, length = (w.end + w.align - 1) & -w.align;
}
- (void)dealloc { free(slot), [super dealloc]; }
- (NSUInteger)encodedLength { return length; }
- (NSUInteger)alignment { return align; }
static const struct slot *slot_of(AstroG57ArgumentLayout *l, uint64_t index, uint64_t *offset) {
    for (const struct slot *s = l->slot; s < l->slot + l->slots; s++) {
        const uint64_t from = index - s->index, step = s->index_stride ? s->index_stride : 1;
        if (index >= s->index && !(from % step) && from / step < s->count) return *offset = s->offset + from / step * s->stride, s;
    }
    return NULL;
}
- (NSUInteger)constantOffsetAtIndex:(NSUInteger)i {
    uint64_t offset;
    return slot_of(self, i, &offset) ? offset : (NSUInteger)-1;
}
@end

/* ---- writing one ---- */

@interface AstroG57ArgumentEncoder () {
    id buffer; /* retained */
    uint8_t *at;
}
@end
@implementation AstroG57ArgumentEncoder
- (void)dealloc { [buffer release], [super dealloc]; }
- (NSUInteger)encodedLength { return [[self layout] encodedLength]; }
- (NSUInteger)alignment { return [[self layout] alignment]; }
- (void)setArgumentBuffer:(id)b offset:(NSUInteger)offset {
    const struct g57m_resource *const r = [b astroResource];
    const NSUInteger n = [self encodedLength];
    uint8_t *to = NULL;
    if (b && (!r || !r->cpu)) astro_refuse("setArgumentBuffer", "the CPU can't write into a private buffer");
    else if (b && (offset > [b length] || n > [b length] - offset || offset % [self alignment])) astro_refuse("setArgumentBuffer", "the arguments don't fit into the buffer there");
    else if (b) to = (uint8_t *)r->cpu + offset;
    [b retain], [buffer release], buffer = b, at = to;
}
/* 8 bytes in one go: a job may be reading those beside them */
static void put(AstroG57ArgumentEncoder *e, NSUInteger index, uint32_t type, const char *what, uint64_t value) {
    uint64_t offset;
    const struct slot *const s = slot_of([e layout], index, &offset);
    if (!e->at) return astro_refuse(what, "no argument buffer is set");
    if (!s || s->type != type) return astro_refuse(what, "the argument buffer has nothing of this kind at that index");
    *(volatile uint64_t *)(void *)(e->at + offset) = value;
}
- (void)setBuffer:(id)b offset:(NSUInteger)offset atIndex:(NSUInteger)i {
    const struct g57m_resource *const r = [b astroResource];
    put(self, i, MTLDataTypePointer, "setBuffer", r ? r->gpu + offset : MALI_NULL_ADDRESS);
}
- (void)setTexture:(id)t atIndex:(NSUInteger)i { put(self, i, MTLDataTypeTexture, "setTexture", t ? astro_texture(t)->handle : 0); }
- (void)setSamplerState:(id)s atIndex:(NSUInteger)i { put(self, i, MTLDataTypeSampler, "setSamplerState", s ? [s astroSampler]->handle : 0); }
- (void)setBuffers:(const id *)b offsets:(const NSUInteger *)o withRange:(NSRange)r {
    for (NSUInteger i = 0; i < r.length; i++) [self setBuffer:b[i] offset:o[i] atIndex:r.location + i];
}
- (void)setTextures:(const id *)t withRange:(NSRange)r {
    for (NSUInteger i = 0; i < r.length; i++) [self setTexture:t[i] atIndex:r.location + i];
}
- (void)setSamplerStates:(const id *)s withRange:(NSRange)r {
    for (NSUInteger i = 0; i < r.length; i++) [self setSamplerState:s[i] atIndex:r.location + i];
}
- (void *)constantDataAtIndex:(NSUInteger)i {
    uint64_t offset;
    if (!at || !slot_of([self layout], i, &offset)) return astro_refuse("constantDataAtIndex", "there is no argument buffer, or nothing at that index"), NULL;
    return at + offset;
}
/* No shader here can use these, so there is nothing to write */
static void refuse(const char *what) { astro_refuse(what, "not offered in argument buffers"); }
- (void)setRenderPipelineState:(id)p atIndex:(NSUInteger)i { refuse("setRenderPipelineState"); }
- (void)setRenderPipelineStates:(const id *)p withRange:(NSRange)r { refuse("setRenderPipelineStates"); }
- (void)setComputePipelineState:(id)p atIndex:(NSUInteger)i { refuse("setComputePipelineState"); }
- (void)setComputePipelineStates:(const id *)p withRange:(NSRange)r { refuse("setComputePipelineStates"); }
- (void)setDepthStencilState:(id)s atIndex:(NSUInteger)i { refuse("setDepthStencilState"); }
- (void)setDepthStencilStates:(const id *)s withRange:(NSRange)r { refuse("setDepthStencilStates"); }
- (void)setIndirectCommandBuffer:(id)c atIndex:(NSUInteger)i { refuse("setIndirectCommandBuffer"); }
- (void)setIndirectCommandBuffers:(const id *)c withRange:(NSRange)r { refuse("setIndirectCommandBuffers"); }
- (void)setAccelerationStructure:(id)a atIndex:(NSUInteger)i { refuse("setAccelerationStructure"); }
- (void)setVisibleFunctionTable:(id)t atIndex:(NSUInteger)i { refuse("setVisibleFunctionTable"); }
- (void)setVisibleFunctionTables:(const id *)t withRange:(NSRange)r { refuse("setVisibleFunctionTables"); }
- (void)setVisibleFunctionTable:(id)t atBufferIndex:(NSUInteger)i { refuse("setVisibleFunctionTable"); }
- (void)setVisibleFunctionTables:(const id *)t withBufferRange:(NSRange)r { refuse("setVisibleFunctionTables"); }
- (void)setIntersectionFunctionTable:(id)t atIndex:(NSUInteger)i { refuse("setIntersectionFunctionTable"); }
- (void)setIntersectionFunctionTables:(const id *)t withRange:(NSRange)r { refuse("setIntersectionFunctionTables"); }
- (void)setIntersectionFunctionTable:(id)t atBufferIndex:(NSUInteger)i { refuse("setIntersectionFunctionTable"); }
- (void)setIntersectionFunctionTables:(const id *)t withBufferRange:(NSRange)r { refuse("setIntersectionFunctionTables"); }
@end

@implementation AstroG57Device (AstroArguments)
- (id)newSamplerStateWithDescriptor:(id)s {
    static const char what[] = "a sampler";
    if (!s) return nil;
    if ([s minFilter] > 1 || [s magFilter] > 1 || [s mipFilter] > 2 || [s borderColor] > 2 || [s compareFunction] > 7 || [s sAddressMode] > 5 || [s tAddressMode] > 5 || [s rAddressMode] > 5)
        return astro_refuse(what, "the GPU has no such filter, address mode or border"), nil;
    if ([s maxAnisotropy] < 1 || [s maxAnisotropy] > 16) return astro_refuse(what, "the anisotropy is from 1 to 16"), nil;
    if ([s reductionMode]) return astro_refuse(what, "the GPU only takes averages, no minimum or maximum"), nil;
    if ([s lodBias] != 0) return astro_refuse(what, "a bias for the level is not offered"), nil;
    return [[AstroG57Sampler alloc] initWithDevice:self samplerDescriptor:s];
}
- (id)newIndirectArgumentBufferLayoutWithStructType:(id)t { return [AstroG57ArgumentLayout new]; } /* Metal calls setStructType: next */
- (id)newArgumentEncoderWithLayout:(id)l { return l ? [[AstroG57ArgumentEncoder alloc] initWithLayout:l device:self] : nil; }
@end
