/* SPDX-License-Identifier: MIT */
/* What all tests share. Each test is a function that runs in a process of its own (main.m). Its lines:
 *   ok  TEST: what was seen {claim claim}     OFF TEST: what is wrong       not TEST: wrong, but the device doesn't claim it either
 * CLAIM names what the device may answer YES to because of this check, by the name of the question. claims.m reads them: no YES without one in the same round. */
#pragma once
#include "metal.h"

struct test { const char *name; void (*run)(void); int parts; /* processes, if not one: 'part' tells them apart */ int seconds; /* if not 60 */ };
extern const struct test basic_tests[], order_tests[], memory_tests[], drawing_tests[], feature_tests[], claim_tests[];

extern id device, queue;
extern int part;
extern const char *running;
extern char **proof; /* for claims: lines "ok NAME" and "OFF NAME" for the claims shown in this round; NULL if not everything has run */
void result(int ok, const char *claims, const char *format, ...) __attribute__((format(printf, 3, 4)));
int spawn(const char *what, const unsigned *ports, unsigned count, int *out); /* this program once more, as somebody else: 'other' runs there. 'out': its output, to read */
int ended(int pid, int seconds);  /* waits, and kills it after that time. What waitpid says, or -1 */
void kill_now(int pid);
extern void (*const others[])(void);
extern const char *const other_names[];
void sleep_ms(unsigned ms);
uint64_t now_ns(void);

#define CHECK(ok, ...) result(ok, NULL, __VA_ARGS__)
#define CLAIM(claims, ok, ...) result(ok, claims, __VA_ARGS__)
#define HEAD "#include <metal_stdlib>\nusing namespace metal;\n"
#define SHARED __attribute__((unused)) static
#define COUNT(a) (sizeof(a) / sizeof(*(a)))

static __thread void *command; /* the command buffer that is being made */

SHARED id object(const char *name) { return [[(id)objc_getClass(name) alloc] init]; }
SHARED id string(const char *s) { return [(id)objc_getClass("NSString") stringWithUTF8String:s]; }
SHARED const char *why(id error) { return error ? [[error localizedDescription] UTF8String] : "no error given"; }
SHARED void need(id o, const char *what, id error) {
    if (o) return;
    CHECK(0, "%s: %s", what, why(error));
    exit(1);
}
SHARED MTLSize size3(NSUInteger w, NSUInteger h, NSUInteger d) { return (MTLSize){w, h, d}; }
SHARED int near(double a, double b, double limit) { return fabs(a - b) <= limit; }
SHARED uint32_t chance(uint32_t *s) { /* the same numbers every time */
    *s ^= *s << 13, *s ^= *s >> 17, *s ^= *s << 5;
    return *s;
}

SHARED id library(const char *source) {
    id error = nil, l = [device newLibraryWithSource:string(source) options:nil error:&error];
    need(l, "compile", error);
    static int count;
    id names = getenv("AIR") ? [l functionNames] : nil;
    for (NSUInteger i = 0; i < [names count]; i++) { /* AIR=FOLDER: what Metal hands to the driver, for gpu/shader-check */
        id name = [names objectAtIndexedSubscript:i];
        char path[1100];
        snprintf(path, sizeof(path), "%s/%s.%d.%d.%s.air", getenv("AIR"), running, part, count++, [name UTF8String]);
        [[[l newFunctionWithName:name] bitcodeData] writeToFile:string(path) atomically:0];
    }
    return l;
}
SHARED id kernel_of(id lib, const char *name) {
    id error = nil, f = [lib newFunctionWithName:string(name)], p = f ? [device newComputePipelineStateWithFunction:f error:&error] : nil;
    need(p, name, error), [f release];
    return p;
}
SHARED id buffer(NSUInteger bytes) {
    id b = [device newBufferWithLength:bytes options:0];
    need(b, "buffer", nil);
    return b;
}
SHARED id private_buffer(NSUInteger bytes) {
    id b = [device newBufferWithLength:bytes options:32];
    need(b, "private buffer", nil);
    return b;
}
SHARED id texture_sketch(NSUInteger type, NSUInteger format, NSUInteger w, NSUInteger h, NSUInteger depth, NSUInteger layers, NSUInteger levels, NSUInteger samples) {
    id d = object("MTLTextureDescriptor");
    [d setTextureType:type];
    [d setPixelFormat:format];
    [d setWidth:w];
    [d setHeight:h];
    [d setDepth:depth];
    [d setArrayLength:layers];
    [d setMipmapLevelCount:levels];
    [d setSampleCount:samples];
    /* read, write, render. Not every format can be written by a kernel, or drawn to */
    const int depths = format >= 250 && format <= 262, packed = format == 1 || (format >= 40 && format <= 43) || format == 93, blocks = format >= 130 && format <= 240;
    [d setUsage:blocks ? 1 : samples > 1 || depths || packed ? 5 : 7];
    [d setStorageMode:samples > 1 ? 2 : 0];
    return d;
}
SHARED id texture_with(NSUInteger type, NSUInteger format, NSUInteger w, NSUInteger h, NSUInteger depth, NSUInteger layers, NSUInteger levels, NSUInteger samples, id heap) {
    id d = texture_sketch(type, format, w, h, depth, layers, levels, samples), t = [heap ? heap : device newTextureWithDescriptor:d];
    [d release];
    need(t, "texture", nil);
    return t;
}
SHARED id texture(NSUInteger format, NSUInteger w, NSUInteger h) { return texture_with(2, format, w, h, 1, 1, 1, 1, nil); }
SHARED MTLRegion region(NSUInteger w, NSUInteger h) { return (MTLRegion){{0, 0, 0}, {w, h, 1}}; }

SHARED id begin(void) { return (id)(command = (void *)[queue commandBuffer]); }
SHARED int finish(const char *what) {
    id c = (id)command;
    [c commit];
    [c waitUntilCompleted];
    if ([c status] == 4) return 1;
    CHECK(0, "%s: the GPU's work failed: %s", what, why([c error]));
    return 0;
}
SHARED int run_kernel(id pipeline, id encoder, MTLSize groups, MTLSize threads, const char *what) {
    [encoder setComputePipelineState:pipeline];
    [encoder dispatchThreadgroups:groups threadsPerThreadgroup:threads];
    [encoder endEncoding];
    return finish(what);
}

/* ---- drawing: squares in clip space, each corner with a place and a colour ---- */

#define DRAWING HEAD "struct v { float4 p [[position]]; float4 c; };\nstruct in { packed_float4 p; packed_float4 c; };\n" \
    "vertex v vs(constant in *a [[buffer(0)]], uint i [[vertex_id]], uint n [[instance_id]]) { v o; o.p = float4(a[i].p); o.p.x += n; o.c = float4(a[i].c); return o; }\nfragment float4 fs(v i [[stage_in]]) { return i.c; }\n"
SHARED id attachment(id of, unsigned i) { return [[of colorAttachments] objectAtIndexedSubscript:i]; }
SHARED id sketch(id lib, const char *vs, const char *fs) { /* a pipeline's description, for a target of format 70 */
    id p = object("MTLRenderPipelineDescriptor");
    [p setVertexFunction:[lib newFunctionWithName:string(vs)]];
    if (fs) [p setFragmentFunction:[lib newFunctionWithName:string(fs)]];
    [attachment(p, 0) setPixelFormat:70];
    return p;
}
SHARED id pipeline_of(id sketch_) {
    id error = nil, p = [device newRenderPipelineStateWithDescriptor:sketch_ error:&error];
    need(p, "render pipeline", error);
    return p;
}
SHARED void square(float v[32], float x0, float y0, float x1, float y1, float z, float r, float g, float b, float a) { /* a strip */
    const float at[4][2] = {{x0, y0}, {x1, y0}, {x0, y1}, {x1, y1}};
    for (int i = 0; i < 4; i++) memcpy(v + 8 * i, (const float[8]){at[i][0], at[i][1], z, 1, r, g, b, a}, 32);
}
SHARED void target(id pass, unsigned i, id t, NSUInteger load, NSUInteger store, double r, double g, double b, double a) { /* load: 0 whatever, 1 what is there, 2 this colour */
    id c = attachment(pass, i);
    [c setTexture:t];
    [c setLoadAction:load];
    [c setStoreAction:store];
    [c setClearColor:(MTLClearColor){r, g, b, a}];
}
SHARED id depth_state(NSUInteger compare, _Bool write, NSUInteger stencil, NSUInteger pass) {
    id d = object("MTLDepthStencilDescriptor"), s = object("MTLStencilDescriptor");
    [d setDepthCompareFunction:compare];
    [d setDepthWriteEnabled:write];
    [s setStencilCompareFunction:stencil];
    [s setDepthStencilPassOperation:pass];
    [d setFrontFaceStencil:s];
    [d setBackFaceStencil:s];
    return [device newDepthStencilStateWithDescriptor:d];
}
