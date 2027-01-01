/* SPDX-License-Identifier: MIT */
/* pipelines/ as Metal's device class and a program call it: every way to make a pipeline, what is refused and why, what the encoders get to see, reflection, and
 * the driver's own kernels. Nothing is drawn or run here. Metal's classes for reflection are made up: they write down what they get. */
#include <pthread.h>
#include <string.h>
#include <unistd.h>

#include "fake.h"
#include "check.h"
#include "dispatch.h"
#include "mali_air_nir.h"
#include "mali_builtin.h"
#include "nir_builder.h"
#include "pipelines_air.h"
#include "pipelines/classes.h"

/* ---- what the stand-in for Metal lacks ---- */

@interface NSObject (Calls)
- (id)compiler;
- (id)newComputePipelineStateWithDescriptor:(id)d options:(NSUInteger)o reflection:(id *)r error:(NSError **)e;
- (void)newComputePipelineStateWithDescriptor:(id)d options:(NSUInteger)o completionHandler:(astro_made)h;
- (id)newRenderPipelineStateWithDescriptor:(id)d options:(NSUInteger)o reflection:(id *)r error:(NSError **)e;
- (void)newRenderPipelineStateWithDescriptor:(id)d options:(NSUInteger)o completionHandler:(astro_made)h;
- (id)newComputePipelineStateWithDescriptor:(id)d options:(NSUInteger)o reflection:(id *)r error:(NSError **)e completionHandler:(astro_made)h;
- (id)newRenderPipelineStateWithDescriptor:(id)d options:(NSUInteger)o reflection:(id *)r error:(NSError **)e completionHandler:(astro_made)h;
- (void)reflectionWithFunction:(id)f options:(NSUInteger)o completionHandler:(astro_reflected)h;
- (void)reflectionWithFunction:(id)f options:(NSUInteger)o sync:(BOOL)s completionHandler:(astro_reflected)h;
- (void)reflectionWithFunction:(id)f options:(NSUInteger)o sync:(BOOL)s binaryArchives:(NSArray *)a completionHandler:(astro_reflected)h;
- (void)reflectionWithFunction:(id)f options:(NSUInteger)o sync:(BOOL)s pipelineLibrary:(id)l completionHandler:(astro_reflected)h;
- (NSUInteger)allocatedSize;
- (NSUInteger)threadExecutionWidth;
- (NSUInteger)staticThreadgroupMemoryLength;
@end

@implementation _MTLDevice (Makers) /* the real class sends all of these to its compiler */
- (id)newComputePipelineStateWithDescriptor:(id)d options:(NSUInteger)o reflection:(id *)r error:(NSError **)e {
    return [[self compiler] newComputePipelineStateWithDescriptor:d options:o reflection:r error:e completionHandler:NULL];
}
- (void)newComputePipelineStateWithDescriptor:(id)d options:(NSUInteger)o completionHandler:(astro_made)h {
    [[self compiler] newComputePipelineStateWithDescriptor:d options:o reflection:NULL error:NULL completionHandler:h];
}
- (id)newRenderPipelineStateWithDescriptor:(id)d options:(NSUInteger)o reflection:(id *)r error:(NSError **)e {
    return [[self compiler] newRenderPipelineStateWithDescriptor:d options:o reflection:r error:e completionHandler:NULL];
}
- (void)newRenderPipelineStateWithDescriptor:(id)d options:(NSUInteger)o completionHandler:(astro_made)h {
    [[self compiler] newRenderPipelineStateWithDescriptor:d options:o reflection:NULL error:NULL completionHandler:h];
}
@end
@implementation _MTLComputePipelineState (Init)
- (id)initWithDevice:(id)d pipelineStateDescriptor:(id)e { return [super init]; }
@end
@implementation _MTLRenderPipelineState (Init)
- (id)initWithDevice:(id)d pipelineStateDescriptor:(id)e { return [super init]; }
@end
static bool opengl;
static BOOL valid = YES;
static dispatch_data_t text(const char *s) { return dispatch_data_create(s, strlen(s), NULL, NULL); }
@implementation NSObject (Descriptors)
- (BOOL)validateWithDevice:(id)d error:(NSError **)e { if (!valid) *e = astro_library_error(77, "Metal says no"); return valid; }
- (NSInteger)forwardProgressUsage { return 2; }
- (BOOL)isLogicOperationEnabled { return opengl; }
- (BOOL)isAlphaTestEnabled { return NO; }
- (BOOL)isTwoSideEnabled { return NO; }
- (BOOL)isPointCoordLowerLeft { return NO; }
- (BOOL)isDepthStencilWriteDisabled { return NO; }
- (NSArray *)vertexPreloadedLibraries { return nil; }
- (NSArray *)fragmentPreloadedLibraries { return nil; }
- (dispatch_data_t)newSerializedComputeDataWithFlags:(NSUInteger)f options:(NSUInteger)o { return text(f ? "?" : "compute"); }
- (dispatch_data_t)newSerializedVertexDataWithFlags:(NSUInteger)f options:(NSUInteger)o error:(NSError **)e { return text(f == 0x1c ? "vertex" : "?"); }
@end
@interface Said : NSObject { @public char first[64], second[64], third[64]; id device; NSUInteger options; }
@end
static void say(char to[64], dispatch_data_t d) { /* what is in the section that holds what the library says */
    const void *b;
    size_t n;
    if (!d) { strcpy(to, "-"); return; }
    dispatch_data_t const m = dispatch_data_create_map(d, &b, &n);
    const uint64_t *const h = b;
    if (n > 0x50 && h[0] == 0x8ef13c710 && !h[3] && !h[5] && !h[9]) snprintf(to, 64, "%.*s", (int)h[7], (const char *)b + h[6]);
    else snprintf(to, 64, "plain %.*s", (int)n, (const char *)b);
    dispatch_release(m);
}
@implementation Said
- (id)initWithSerializedData:(dispatch_data_t)k serializedStageInputDescriptor:(dispatch_data_t)s device:(id)d options:(NSUInteger)o flags:(uint64_t)f {
    return say(first, k), say(third, s), device = d, options = o, self;
}
- (id)initWithVertexData:(dispatch_data_t)v fragmentData:(dispatch_data_t)f serializedVertexDescriptor:(dispatch_data_t)s device:(id)d options:(NSUInteger)o flags:(uint64_t)g {
    return say(first, v), say(second, f), say(third, s), device = d, options = o, self;
}
@end
@implementation MTLComputePipelineReflection
+ (id)alloc { return (id)[Said alloc]; }
@end
@implementation MTLRenderPipelineReflection
+ (id)alloc { return (id)[Said alloc]; }
@end

@interface Code : NSData { @public const void *b; size_t n; }
@end
@implementation Code
- (const void *)bytes { return b; }
- (NSUInteger)length { return n; }
@end
@interface Function : NSObject { @public const char *name; NSUInteger type, patch; struct air air; const char *says; }
@end
@implementation Function
- (NSString *)name { return [NSString stringWithUTF8String:name]; }
- (NSUInteger)functionType { return type; }
- (NSUInteger)patchType { return patch; }
- (id)data:(const void *)b bytes:(size_t)n {
    if (!n) return nil;
    Code *const c = [[Code new] autorelease];
    return c->b = b, c->n = n, c;
}
- (NSData *)bitcodeData { return [self data:air.data bytes:air.size]; }
- (NSData *)reflectionData { return [self data:says bytes:says ? strlen(says) : 0]; }
@end
static Function *function(const char *file, const char *name, NSUInteger type, const char *says) {
    Function *const f = [[Function new] autorelease];
    return f->name = name, f->type = type, f->air = air_of_file(file), f->says = says, f;
}

@interface NSObject (Setters)
- (void)setComputeFunction:(id)f;
- (void)setVertexFunction:(id)f;
- (void)setFragmentFunction:(id)f;
- (void)setLinkedFunctions:(id)l;
- (void)setStageInputDescriptor:(id)d;
- (void)setVertexDescriptor:(id)d;
- (void)setRequiredThreadsPerThreadgroup:(MTLSize)s;
- (void)setMaxTotalThreadsPerThreadgroup:(NSUInteger)n;
- (void)setRasterSampleCount:(NSUInteger)n;
- (void)setRasterizationEnabled:(BOOL)b;
- (void)setDepthAttachmentPixelFormat:(NSUInteger)f;
- (void)setStencilAttachmentPixelFormat:(NSUInteger)f;
- (void)setPixelFormat:(NSUInteger)f;
- (void)setWriteMask:(NSUInteger)m;
- (void)setBlendingEnabled:(BOOL)b;
- (void)setSourceRGBBlendFactor:(NSUInteger)f;
- (void)setDestinationRGBBlendFactor:(NSUInteger)f;
- (void)setSourceAlphaBlendFactor:(NSUInteger)f;
- (void)setDestinationAlphaBlendFactor:(NSUInteger)f;
- (void)setAlphaBlendOperation:(NSUInteger)f;
- (void)setFormat:(NSUInteger)f;
- (void)setOffset:(NSUInteger)o;
- (void)setBufferIndex:(NSUInteger)i;
- (void)setStride:(NSUInteger)s;
- (void)setStepFunction:(NSUInteger)f;
- (void)setStepRate:(NSUInteger)r;
@end
@interface Linked : NSObject { @public NSArray *open, *closed, *binary; }
@end
@implementation Linked
- (id)copyWithZone:(void *)z { return [self retain]; }
- (NSArray *)functions { return open; }
- (NSArray *)privateFunctions { return closed; }
- (NSArray *)binaryFunctions { return binary; }
@end

/* ---- the tests ---- */

static id device;
static id make_descriptor(const char *c) { return [[objc_getClass(c) new] autorelease]; }
static id make(id d, bool draws, NSUInteger options, id *r, NSError **e) {
    return [draws ? [device newRenderPipelineStateWithDescriptor:d options:options reflection:r error:e]
                  : [device newComputePipelineStateWithDescriptor:d options:options reflection:r error:e] autorelease];
}
/* Refused, the same way both at once and later, and the text has 'why' in it */
static void refused(id d, bool draws, NSUInteger options, const char *why) {
    NSError *e = nil;
    id r = device;
    CHECK(!make(d, draws, options, &r, &e), "%s: it was made", why);
    CHECK(e && strstr([[e localizedDescription] UTF8String], why), "%s, and not: %s", why, e ? [[e localizedDescription] UTF8String] : "nothing");
    CHECK(!r);
    __block int calls = 0;
    astro_made h = ^(id p, id r2, NSError *later) { __atomic_add_fetch(&calls, !p && !r2 && later && strstr([[later localizedDescription] UTF8String], why) ? 1 : 100, __ATOMIC_RELEASE); };
    draws ? [device newRenderPipelineStateWithDescriptor:d options:options completionHandler:h] : [device newComputePipelineStateWithDescriptor:d options:options completionHandler:h];
    for (unsigned i = 0; i < 20000 && !__atomic_load_n(&calls, __ATOMIC_ACQUIRE); i++) usleep(1000);
    CHECK(calls == 1, "%s: later %d", why, calls);
    CHECK(!make(d, draws, options, NULL, NULL));
}
static id compute(Function *f) { id d = make_descriptor("MTLComputePipelineDescriptor"); return [d setComputeFunction:f], d; }

static void kernels(void) {
    Function *const f = function("slow_add", "slow_add", MTLFunctionTypeKernel, "says add");
    id d = compute(f);
    NSError *e = astro_library_error(1, "old");
    id r = nil;
    AstroG57ComputePipeline *p = make(d, false, 0, &r, &e);
    const struct g57m_compute_pipeline *c = [p astroComputePipeline];
    CHECK(p && !e && !r);
    if (!p) return;
    CHECK([p maxTotalThreadsPerThreadgroup] == 512 && [p threadExecutionWidth] == 16 && [p staticThreadgroupMemoryLength] == 0 && [p forwardProgressUsage] == 2);
    CHECK([p allocatedSize] > c->binary->function[0].code.size);
    CHECK(c->max_threads == 512 && c->plain_threads == 512 && !c->required[0] && !c->combined.descriptor && c->slots.buffer_read == 1 && c->slots.argument_buffers);
    CHECK(c->code.cpu && !memcmp(c->code.cpu, c->binary->function[0].code.data, c->binary->function[0].code.size), "the code isn't where it belongs");

    p = make(d, false, 3, &r, &e);
    Said *const s = r;
    CHECK(p && s && !strcmp(s->first, "says add") && !strcmp(s->third, "plain compute") && s->device == device && s->options == 3, "%s, %s", s ? s->first : "nothing", s ? s->third : "");

    [d setRequiredThreadsPerThreadgroup:(MTLSize){8, 4, 2}];
    p = make(d, false, 0, NULL, NULL), c = [p astroComputePipeline];
    CHECK(p && c->required[0] == 8 && c->required[1] == 4 && c->required[2] == 2 && c->max_threads == 64);
    [d setRequiredThreadsPerThreadgroup:(MTLSize){8, 0, 2}], refused(d, false, 0, "8 x 0 x 2");
    [d setRequiredThreadsPerThreadgroup:(MTLSize){0, 0, 0}], [d setMaxTotalThreadsPerThreadgroup:1024];
    p = make(d, false, 0, NULL, NULL), c = [p astroComputePipeline];
    CHECK(p && [p maxTotalThreadsPerThreadgroup] == 1024 && c->plain_threads == 512 && c->combined.descriptor && c->binary->functions == 2);
    [d setMaxTotalThreadsPerThreadgroup:1025], refused(d, false, 0, "1025 threads");
    [d setMaxTotalThreadsPerThreadgroup:0];

    refused(d, false, MTLPipelineOptionFailOnBinaryArchiveMiss, "no binary archive");
    refused(nil, false, 0, "no descriptor");
    refused(compute(nil), false, 0, "no kernel function");
    f->says = NULL, refused(d, false, 1, "doesn't say what it binds"), f->says = "says add";
    f->type = MTLFunctionTypeVertex, refused(d, false, 0, "slow_add is not a kernel"), f->type = MTLFunctionTypeKernel;
    valid = NO, refused(d, false, 0, "Metal says no"), valid = YES;
    const struct air air = f->air;
    f->air.size /= 2, refused(d, false, 0, "kernel slow_add: "), f->air.size = 0, refused(d, false, 0, "has no code"), f->air = air;
    free(air.data);
}

static void linked(void) {
    Function *const f = function("linked", "linked", MTLFunctionTypeKernel, NULL), *const shape = function("shape", "shape", 5, NULL);
    Linked *const l = [[Linked new] autorelease];
    id d = compute(f);
    [d setLinkedFunctions:l], [d setStageInputDescriptor:make_descriptor("MTLStageInputOutputDescriptor")];
    id const in = [d stageInputDescriptor]; /* it has its own copy */
    id a = [[in attributes] objectAtIndexedSubscript:1], y = [[in layouts] objectAtIndexedSubscript:3];
    [a setFormat:29], [a setBufferIndex:3], [a setOffset:4], [y setStride:16], [y setStepFunction:5];
    refused(d, false, 0, "kernel linked: ");
    for (unsigned hidden = 0; hidden < 2; hidden++) { /* as a public one, or a private one */
        l->open = hidden ? nil : [NSArray arrayWithObjects:(const id[]){shape} count:1], l->closed = hidden ? [NSArray arrayWithObjects:(const id[]){shape} count:1] : nil;
        NSError *e = nil;
        id p = make([[d copy] autorelease], false, 0, NULL, &e);
        const struct g57m_compute_pipeline *const c = [p astroComputePipeline];
        CHECK(p && c->slots.buffer_read == 8 && c->slots.buffer_written == 1, "%s, read %x, written %x", e ? [[e localizedDescription] UTF8String] : "", p ? c->slots.buffer_read : 0, p ? c->slots.buffer_written : 0);
    }
    [y setStepFunction:1], refused(d, false, 0, "step function 1"), [y setStepFunction:5];
    [a setFormat:0], refused(d, false, 0, "stage input 1"), [a setFormat:29];
    l->binary = [NSArray arrayWithObjects:(const id[]){shape} count:1], refused(d, false, 0, "no function pointers"), l->binary = nil;
    free(f->air.data), free(shape->air.data);
}

static void drawing(void) {
    Function *const v = function("corner", "corner", MTLFunctionTypeVertex, "says corner"), *const f = function("pair", "pair", MTLFunctionTypeFragment, "says pair");
    Function *const spread = function("spread", "spread", MTLFunctionTypeVertex, "says spread"), *const gather = function("gather", "gather", MTLFunctionTypeFragment, "says gather");
    id d = make_descriptor("MTLRenderPipelineDescriptor"), t = [[d colorAttachments] objectAtIndexedSubscript:0], r = nil;
    NSError *e = nil;
    [d setVertexFunction:v], [d setFragmentFunction:f], [t setPixelFormat:80], [t setWriteMask:8 | 4 | 1]; /* BGRA8, all but blue */
    [d setDepthAttachmentPixelFormat:252]; /* Depth32Float */
    id p = make(d, true, 2, &r, &e);
    const struct g57m_render_pipeline *c = [p astroRenderPipeline];
    CHECK(p, "%s", e ? [[e localizedDescription] UTF8String] : "");
    if (!p) return;
    Said *const s = r;
    CHECK(s && !strcmp(s->first, "says corner") && !strcmp(s->second, "says pair") && !strcmp(s->third, "plain vertex") && s->options == 2, "%s, %s, %s", s->first, s->second, s->third);
    CHECK(c->color[0] == 80 && !c->color[1] && c->depth == 252 && !c->stencil && c->samples == 1 && c->rasterizes && !c->writes_depth && !c->writes_stencil);
    CHECK(c->pipeline.written == 1 && c->pipeline.shades && !c->vertex_buffers && c->slots[0].buffer_read == 1 && c->slots[1].buffer_read == 1);
    CHECK([p allocatedSize] >= c->binary->function[0].code.size + c->binary->function[1].code.size);
    uint32_t some[4];
    memcpy(some, c->pipeline.blend_word[0], 16);
    [t setWriteMask:15], p = make(d, true, 0, NULL, NULL), c = [p astroRenderPipeline];
    CHECK(p && memcmp(some, c->pipeline.blend_word[0], 16), "the write mask changes nothing");

    /* blending: what the request says, as Mesa names it */
    struct astro_wish w = {.draws = true};
    [t setBlendingEnabled:YES], [t setWriteMask:8], [t setSourceRGBBlendFactor:6], [t setDestinationRGBBlendFactor:5], [t setSourceAlphaBlendFactor:10], [t setDestinationAlphaBlendFactor:3],
        [t setAlphaBlendOperation:2];
    CHECK(astro_wish_render(&w, d), "%s", w.why);
    const struct pan_blend_equation *const b = &w.request.fixed.blend[0];
    CHECK(b->blend_enable && b->color_mask == 1 && b->rgb_func == PIPE_BLEND_ADD && b->rgb_src_factor == PIPE_BLENDFACTOR_DST_COLOR && b->rgb_dst_factor == PIPE_BLENDFACTOR_INV_SRC_ALPHA &&
          b->alpha_func == PIPE_BLEND_REVERSE_SUBTRACT && b->alpha_src_factor == PIPE_BLENDFACTOR_ONE && b->alpha_dst_factor == PIPE_BLENDFACTOR_INV_SRC_ALPHA);
    astro_wish_end(&w);
    CHECK(make(d, true, 0, NULL, &e), "%s", e ? [[e localizedDescription] UTF8String] : "");
    [t setSourceRGBBlendFactor:19], refused(d, true, 0, "blend factor 19"), [t setSourceRGBBlendFactor:1];
    [t setPixelFormat:1000000], refused(d, true, 0, "pixel format 1000000"), [t setPixelFormat:80];
    [d setDepthAttachmentPixelFormat:80], refused(d, true, 0, "can't be a depth"), [d setDepthAttachmentPixelFormat:260]; /* Depth32Float_Stencil8 */
    [d setStencilAttachmentPixelFormat:252], refused(d, true, 0, "can't be a stencil"), [d setStencilAttachmentPixelFormat:260];
    [d setRasterSampleCount:4], p = make(d, true, 0, NULL, &e), c = [p astroRenderPipeline];
    CHECK(p && c->samples == 4 && c->stencil == 260, "%s", e ? [[e localizedDescription] UTF8String] : "");
    [d setRasterSampleCount:2], refused(d, true, 0, "2 samples"), [d setRasterSampleCount:1];
    opengl = true, refused(d, true, 0, "only OpenGL"), opengl = false;
    v->patch = 1, refused(d, true, 0, "tessellator"), v->patch = 0;
    [d setFragmentFunction:v], refused(d, true, 0, "corner is not a fragment"), [d setFragmentFunction:nil];
    p = make(d, true, 1, &r, &e), c = [p astroRenderPipeline];
    CHECK(p && !c->pipeline.shades && !strcmp(((Said *)r)->second, "-"), "without a fragment function");
    [d setFragmentFunction:f], [d setRasterizationEnabled:NO], p = make(d, true, 1, &r, &e), c = [p astroRenderPipeline];
    CHECK(p && !c->rasterizes && !c->pipeline.shades, "without rasterization");
    [d setRasterizationEnabled:YES];

    /* attributes */
    id y = make_descriptor("MTLVertexDescriptor");
    static const struct { NSUInteger format, offset, buffer; } at[5] = {{31, 0, 2}, {29, 16, 2}, {29, 0, 30}, {0, 0, 0}, {9, 8, 30}};
    for (unsigned i = 0; i < 5; i++) {
        id a = [[y attributes] objectAtIndexedSubscript:i];
        [a setFormat:at[i].format], [a setOffset:at[i].offset], [a setBufferIndex:at[i].buffer];
    }
    id l = [[y layouts] objectAtIndexedSubscript:30];
    [[[y layouts] objectAtIndexedSubscript:2] setStride:24], [l setStride:12], [l setStepFunction:2], [l setStepRate:3];
    [d setVertexFunction:spread], [d setFragmentFunction:gather], [d setVertexDescriptor:y], [[[d colorAttachments] objectAtIndexedSubscript:1] setPixelFormat:115]; /* RGBA16Float */
    p = make(d, true, 1, &r, &e), c = [p astroRenderPipeline];
    CHECK(p && c->vertex_buffers == (1u << 30 | 4), "%s, buffers %x", e ? [[e localizedDescription] UTF8String] : "", p ? c->vertex_buffers : 0);
    CHECK(p && !strcmp(((Said *)r)->third, "plain vertex"), "the vertex descriptor is missing in the reflection");
    for (unsigned i = 0; p && i < c->pipeline.buffers; i++) {
        const struct mali_layout *const o = &c->pipeline.layout[i];
        CHECK(c->pipeline.buffer[i] == 30 ? o->stride == 12 && o->rate == 3 && o->step == MALI_STEP_INSTANCE : o->stride == 24 && o->step == MALI_STEP_VERTEX, "buffer %u", c->pipeline.buffer[i]);
    }
    y = [d vertexDescriptor], l = [[y layouts] objectAtIndexedSubscript:30];
    [l setStepFunction:3], refused(d, true, 0, "no tessellation"), [l setStepFunction:2];
    [l setStride:~0ul], refused(d, true, 0, "takes the stride"), [l setStride:12];
    [[[y attributes] objectAtIndexedSubscript:7] setFormat:999], refused(d, true, 0, "attribute 7 has format 999");
    free(v->air.data), free(f->air.data), free(spread->air.data), free(gather->air.data);
}

/* A pipeline that is gone leaves its memory to the next ones */
static void again(void) {
    enum { N = 300 };
    Function *const f = function("slow_add", "slow_add", MTLFunctionTypeKernel, NULL);
    uint64_t low = ~0ull, high = 0;
    for (unsigned i = 0; i < N; i++) {
        void *const pool = objc_autoreleasePoolPush();
        const struct g57m_compute_pipeline *const c = [(AstroG57ComputePipeline *)make(compute(f), false, 0, NULL, NULL) astroComputePipeline];
        if (c) low = MIN2(low, c->code.gpu), high = MAX2(high, c->code.gpu + c->code.bytes);
        objc_autoreleasePoolPop(pool);
    }
    CHECK(high > low && high - low < N / 4 * 4096, "%llu bytes for the code of one at a time", (unsigned long long)(high - low));
    free(f->air.data);
}

/* Many at once, later; the program changes and drops its descriptor at once, and makes more pipelines in its blocks */
static void later(void) {
    enum { N = 24 };
    Function *const f = function("slow_add", "slow_add", MTLFunctionTypeKernel, "says add");
    __block atomic_int good = 0, done = 0;
    for (unsigned i = 0; i < N; i++) {
        void *const pool = objc_autoreleasePoolPush();
        id d = compute(f);
        [d setMaxTotalThreadsPerThreadgroup:i % 8 * 16 + 16];
        [device newComputePipelineStateWithDescriptor:d options:i & 1 completionHandler:^(id p, id r, NSError *e) {
            id q = compute(f);
            [q setMaxTotalThreadsPerThreadgroup:200 + i % 4];
            id more = make(q, false, 0, NULL, NULL);
            good += p && !e && [p maxTotalThreadsPerThreadgroup] == i % 8 * 16 + 16 && !r == !(i & 1) && [more maxTotalThreadsPerThreadgroup] == 200 + i % 4;
            done++;
        }];
        [d setMaxTotalThreadsPerThreadgroup:7], [d setComputeFunction:nil];
        objc_autoreleasePoolPop(pool);
    }
    for (unsigned i = 0; i < 60000 && done < N; i++) usleep(1000);
    CHECK(good == N, "%d of %d, %d are done", good, N, done);
    free(f->air.data);
}

static void reflection(void) {
    Function *const f = function("slow_add", "slow_add", MTLFunctionTypeKernel, "says add");
    id c = [device compiler];
    CHECK(c && c == [device compiler]);
    char got[64] = "", *const g = got;
    __block NSUInteger status = 9;
    astro_reflected h = ^(NSUInteger s, dispatch_data_t d, NSString *e) { status = s, say(g, d); CHECK(!s == !e && !s == !!d); };
    [c reflectionWithFunction:f options:3 sync:YES binaryArchives:nil completionHandler:h], CHECK(!status && !strcmp(got, "says add"), "%s", got);
    [c reflectionWithFunction:f options:3 sync:YES pipelineLibrary:nil completionHandler:h], CHECK(!status);
    [c reflectionWithFunction:f options:3 completionHandler:h], CHECK(!status);
    f->says = NULL, [c reflectionWithFunction:f options:3 sync:NO completionHandler:h], CHECK(status && !strcmp(got, "-"));
    [c reflectionWithFunction:f options:ASTRO_OPTION_STITCHING sync:YES completionHandler:h], CHECK(status, "a kernel isn't stitchable");
    free(f->air.data);
}

/* ---- the driver's own kernels ---- */

/* Mesa looks up an option for its developers once, on whatever thread comes first: each writes the same */
const char *__tsan_default_suppressions(void) { return "race:should_skip_nir"; }

static atomic_int makes;
static struct nir_shader *fill(const void *parameter) {
    makes++, usleep(20000); /* so that the others come while it is made */
    nir_builder s = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, mf_nir_options(NULL), "fill"), *const b = &s;
    b->shader->info.workgroup_size[0] = 4, b->shader->info.workgroup_size[1] = 2, b->shader->info.workgroup_size[2] = 1;
    nir_def *const to = nir_load_push_constant(b, 1, 64, nir_imm_int(b, 0), .base = 8 * 2, .range = 8);
    nir_store_global(b, nir_imm_int(b, *(const int *)parameter), nir_iadd(b, to, nir_u2u64(b, nir_imul_imm(b, nir_channel(b, nir_load_global_invocation_id(b, 32), 0), 4))));
    return b->shader;
}
static const struct g57m_builtin FILL = {"fill", fill, 4};
static void *asks(void *parameter) { return (void *)g57m_builtin(astro_device(device), &FILL, parameter); }
static void builtins(void) {
    int numbers[2] = {7, 8};
    pthread_t t[8];
    void *p[8];
    for (unsigned i = 0; i < 8; i++) pthread_create(&t[i], NULL, asks, &numbers[i & 1]);
    for (unsigned i = 0; i < 8; i++) pthread_join(t[i], &p[i]);
    for (unsigned i = 2; i < 8; i++) CHECK(p[i] == p[i & 1], "two of the same");
    CHECK(p[0] && p[1] && p[0] != p[1] && makes == 2, "made %d times", makes);
    const struct g57m_compute_pipeline *const c = p[0];
    if (c) CHECK(c->binary->function[0].group[0] == 4 && c->max_threads == 8 && c->slots.buffer_written & 4 && c->code.cpu, "group %u, written %x", c->binary->function[0].group[0], c->slots.buffer_written);
    CHECK(asks(&numbers[0]) == p[0] && makes == 2);
}

int main(void) {
    void *const pool = objc_autoreleasePoolPush();
    device = [[AstroG57Device alloc] initWithAcceleratorPort:0];
    if (!device) return fprintf(stderr, "no device\n"), 1;
    kernels(), linked(), drawing(), again(), later(), reflection(), builtins();
    objc_autoreleasePoolPop(pool);
    fake_idle(), [device release], fake_idle();
    if (fake_living("AstroG57")) fake_print_living("AstroG57");
    CHECK(!fake_living("AstroG57"), "%u objects are left", fake_living("AstroG57"));
    CHECK(!fake_living("MTLComputePipelineDescriptor") && !fake_living("Said"));
    return check_end("pipelines") || fake_wrongs();
}
