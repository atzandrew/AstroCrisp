/* SPDX-License-Identifier: MIT */
/* The pipelines of the bundle on the real Metal, in Recovery under QEMU (pipelines_bundle.sh): its library, function, descriptor and reflection classes, and its ways to
 * our compiler. argv: the bundle's program, and libraries of that macOS, whose kernels are made with reflection. Our own library (pipelines_library.py) is a section here */
#include <dlfcn.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "g57m_objc.h"
#include "g57m_pipeline.h"
#include "program.h"
#include "spi/pipelines.h"

@interface NSObject (Bundle)
- (id)initWithAcceleratorPort:(uint32_t)port;
- (id)newLibraryWithData:(dispatch_data_t)d error:(NSError **)e;
- (id)newLibraryWithURL:(id)u error:(NSError **)e;
- (id)newLibraryWithSource:(NSString *)s options:(id)o error:(NSError **)e;
- (id)newFunctionWithName:(NSString *)n;
- (id)newFunctionWithName:(NSString *)n constantValues:(id)c error:(NSError **)e;
- (NSArray *)functionNames;
- (id)newComputePipelineStateWithFunction:(id)f error:(NSError **)e;
- (void)newComputePipelineStateWithFunction:(id)f completionHandler:(void (^)(id, NSError *))h;
- (id)newComputePipelineStateWithFunction:(id)f options:(NSUInteger)o reflection:(id *)r error:(NSError **)e;
- (id)newComputePipelineStateWithDescriptor:(id)d options:(NSUInteger)o reflection:(id *)r error:(NSError **)e;
- (void)newComputePipelineStateWithDescriptor:(id)d options:(NSUInteger)o completionHandler:(void (^)(id, id, NSError *))h;
- (id)newRenderPipelineStateWithDescriptor:(id)d error:(NSError **)e;
- (id)newRenderPipelineStateWithDescriptor:(id)d options:(NSUInteger)o reflection:(id *)r error:(NSError **)e;
- (void)newRenderPipelineStateWithDescriptor:(id)d completionHandler:(void (^)(id, NSError *))h;
- (NSDictionary *)functionConstantsDictionary;
- (NSArray *)vertexAttributes;
- (NSUInteger)count;
- (NSArray *)bindings;
- (NSArray *)vertexBindings;
- (NSArray *)fragmentBindings;
- (NSUInteger)index;
- (id)bufferPointerType;
- (BOOL)elementIsArgumentBuffer;
- (NSUInteger)bufferDataSize;
- (id)newArgumentEncoderWithBufferIndex:(NSUInteger)i;
- (NSUInteger)encodedLength;
- (NSUInteger)type;
- (void)setComputeFunction:(id)f;
- (void)setVertexFunction:(id)f;
- (void)setFragmentFunction:(id)f;
- (void)setPixelFormat:(NSUInteger)f;
- (void)setLinkedFunctions:(id)l;
- (void)setFunctions:(NSArray *)f;
- (void)setStageInputDescriptor:(id)d;
- (void)setVertexDescriptor:(id)d;
- (void)setFormat:(NSUInteger)f;
- (void)setOffset:(NSUInteger)o;
- (void)setBufferIndex:(NSUInteger)i;
- (void)setStride:(NSUInteger)s;
- (void)setStepFunction:(NSUInteger)f;
- (void)setMaxTotalThreadsPerThreadgroup:(NSUInteger)n;
- (void)setConstantValue:(const void *)v type:(NSUInteger)t atIndex:(NSUInteger)i;
@end
@interface NSURL : NSObject
+ (id)fileURLWithPath:(NSString *)p;
@end
const char *object_getClassName(id o);
id objc_storeWeak(id *at, id o), objc_loadWeak(id *at);
struct mach_header_64 { uint32_t magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved; };
extern const struct mach_header_64 _mh_execute_header;
uint8_t *getsectiondata(const struct mach_header_64 *of, const char *segment, const char *section, unsigned long *size);

static id device, library;
static unsigned reflections, argument_encoders;
static const char *text(NSError *e) { return e ? [[e localizedDescription] UTF8String] : "nothing"; }
static id make_descriptor(const char *c) { return [[[objc_getClass(c) alloc] init] autorelease]; }
static id function(const char *name) {
    const id f = [[library newFunctionWithName:[NSString stringWithUTF8String:name]] autorelease];
    CHECK(f, "no function %s", name);
    return f;
}
static bool code(const struct g57m_piece *c) { return c->cpu && c->gpu && c->bytes && *(const uint64_t *)c->cpu; }

static void kernels(void) {
    NSError *e = nil;
    id p = [[device newComputePipelineStateWithFunction:function("slow_add") error:&e] autorelease];
    CHECK(p && !e, "%s", text(e));
    if (!p) return;
    const struct g57m_compute_pipeline *c = [p astroComputePipeline];
    CHECK(!strcmp(object_getClassName(p), "AstroG57ComputePipeline") && [p device] == device);
    CHECK([p maxTotalThreadsPerThreadgroup] == 512 && [p threadExecutionWidth] == 16 && c->slots.buffer_read == 1 && code(&c->code));
    id d = make_descriptor("MTLComputePipelineDescriptor");
    [d setComputeFunction:function("slow_add")], [d setMaxTotalThreadsPerThreadgroup:1024], [d setLabel:@"seven"];
    p = [[device newComputePipelineStateWithDescriptor:d options:0 reflection:NULL error:&e] autorelease], c = [p astroComputePipeline];
    CHECK(p && [p maxTotalThreadsPerThreadgroup] == 1024 && c->combined.descriptor && [[p label] isEqual:@"seven"], "%s", text(e));

    /* stage input and a linked function */
    d = make_descriptor("MTLComputePipelineDescriptor");
    const id in = make_descriptor("MTLStageInputOutputDescriptor"), a = [[in attributes] objectAtIndexedSubscript:1], y = [[in layouts] objectAtIndexedSubscript:3];
    const id l = make_descriptor("MTLLinkedFunctions"), shape = function("shape");
    [a setFormat:29], [a setBufferIndex:3], [a setOffset:4], [y setStride:16], [y setStepFunction:5];
    [d setComputeFunction:function("linked")], [d setStageInputDescriptor:in];
    if (shape) [l setFunctions:[NSArray arrayWithObjects:(const id[]){shape} count:1]];
    [d setLinkedFunctions:l];
    p = [[device newComputePipelineStateWithDescriptor:d options:0 reflection:NULL error:&e] autorelease], c = [p astroComputePipeline];
    CHECK(p && c->slots.buffer_read == 8 && c->slots.buffer_written == 1, "%s", text(e));
}

static id drawing(void) {
    const id d = make_descriptor("MTLRenderPipelineDescriptor");
    [d setVertexFunction:function("corner")], [d setFragmentFunction:function("pair")], [[[d colorAttachments] objectAtIndexedSubscript:0] setPixelFormat:80];
    return d;
}
static void drawings(void) {
    NSError *e = nil;
    id p = [[device newRenderPipelineStateWithDescriptor:drawing() error:&e] autorelease];
    CHECK(p && !e, "%s", text(e));
    if (!p) return;
    const struct g57m_render_pipeline *c = [p astroRenderPipeline];
    CHECK(!strcmp(object_getClassName(p), "AstroG57RenderPipeline") && c->color[0] == 80 && c->samples == 1 && c->pipeline.shades && code(&c->code));
    const id d = make_descriptor("MTLRenderPipelineDescriptor"), y = make_descriptor("MTLVertexDescriptor");
    static const struct { NSUInteger format, offset, buffer; } at[5] = {{31, 0, 2}, {29, 16, 2}, {29, 0, 30}, {0, 0, 0}, {9, 8, 30}};
    for (unsigned i = 0; i < 5; i++) {
        const id a = [[y attributes] objectAtIndexedSubscript:i];
        [a setFormat:at[i].format], [a setOffset:at[i].offset], [a setBufferIndex:at[i].buffer];
    }
    [[[y layouts] objectAtIndexedSubscript:2] setStride:24], [[[y layouts] objectAtIndexedSubscript:30] setStride:12];
    [d setVertexFunction:function("spread")], [d setFragmentFunction:function("gather")], [d setVertexDescriptor:y];
    [[[d colorAttachments] objectAtIndexedSubscript:0] setPixelFormat:80], [[[d colorAttachments] objectAtIndexedSubscript:1] setPixelFormat:115];
    p = [[device newRenderPipelineStateWithDescriptor:d error:&e] autorelease], c = [p astroRenderPipeline];
    CHECK(p && c->vertex_buffers == (1u << 30 | 4), "%s, buffers %x", text(e), p ? c->vertex_buffers : 0);
}

/* The program gets an error that names the cause, at once and later */
static void refusal(const char *name, NSUInteger options, const char *why) {
    NSError *e = nil;
    id r = nil;
    const id d = make_descriptor("MTLComputePipelineDescriptor");
    [d setComputeFunction:function(name)];
    CHECK(![device newComputePipelineStateWithDescriptor:d options:options reflection:&r error:&e] && !r);
    CHECK(strstr(text(e), why), "%s, and not: %s", why, text(e));
    printf("PIPELINES refused: %s\n", text(e));
    __block atomic_int answer = 0; /* 1 right, 100 wrong */
    [device newComputePipelineStateWithDescriptor:d options:options completionHandler:^(id p, id r2, NSError *later) { answer += !p && !r2 && strstr(text(later), why) ? 1 : 100; }];
    for (unsigned i = 0; i < 600 && !answer; i++) usleep(100000);
    CHECK(answer == 1, "%s, later: %d", why, answer);
}

/* All makers from several threads; each program's block runs once, after its caller has dropped everything */
enum { THREADS = 4, ROUNDS = 6 };
static atomic_uint called, good;
static void *makes(void *number) {
    for (unsigned i = 0; i < ROUNDS; i++) {
        void *const pool = objc_autoreleasePoolPush();
        const id d = make_descriptor("MTLComputePipelineDescriptor");
        const NSUInteger n = 16 * (1 + (i + (uintptr_t)number) % 5);
        [d setComputeFunction:function("slow_add")], [d setMaxTotalThreadsPerThreadgroup:n];
        [device newComputePipelineStateWithDescriptor:d options:0 completionHandler:^(id p, id r, NSError *e) { good += p && !r && !e && [p maxTotalThreadsPerThreadgroup] == n, called++; }];
        [d setMaxTotalThreadsPerThreadgroup:7]; /* too late for the one above */
        [device newComputePipelineStateWithFunction:function("slow_add") completionHandler:^(id p, NSError *e) { good += p && !e, called++; }];
        [device newRenderPipelineStateWithDescriptor:drawing() completionHandler:^(id p, NSError *e) { good += p && !e, called++; }];
        const id p = [[device newRenderPipelineStateWithDescriptor:drawing() error:NULL] autorelease];
        good += p != nil, called++;
        objc_autoreleasePoolPop(pool);
    }
    return NULL;
}
static void threads(void) {
    pthread_t t[THREADS];
    for (uintptr_t i = 0; i < THREADS; i++) pthread_create(&t[i], NULL, makes, (void *)i);
    for (unsigned i = 0; i < THREADS; i++) pthread_join(t[i], NULL);
    for (unsigned i = 0; i < 1200 && called < THREADS * ROUNDS * 4; i++) usleep(100000);
    usleep(200000); /* one that comes twice */
    CHECK(called == THREADS * ROUNDS * 4 && good == called, "%u called, %u right", called, good);
    printf("PIPELINES %u from %u threads\n", called, THREADS);
}

/* Functions of this macOS: what Apple's classes say about their arguments has to go together with what our compiler found. A fragment function comes with the
 * library's first vertex function, whatever that is: only what is bound counts here */
static void same(id f, NSArray *bindings, const struct g57m_slots *s) {
    uint32_t said = 0;
    for (NSUInteger k = 0; k < [bindings count]; k++) if ([[bindings objectAtIndex:k] type] == 0) said |= 1u << [[bindings objectAtIndex:k] index];
    CHECK(!((s->buffer_read | s->buffer_written) & ~said), "%s: buffers %x, and its reflection says %x", [[f name] UTF8String], s->buffer_read | s->buffer_written, said);
}
/* An argument encoder is Apple's own, from what our compiler hands on about the function; the layout behind it is ours */
static void encoders(id f, NSArray *bindings) {
    for (NSUInteger k = 0; k < [bindings count]; k++) {
        const id b = [bindings objectAtIndex:k];
        if ([b type] || ![[b bufferPointerType] elementIsArgumentBuffer]) continue;
        const id e = [[f newArgumentEncoderWithBufferIndex:[b index]] autorelease];
        CHECK(e && [e encodedLength] && [e encodedLength] == [b bufferDataSize], "%s, buffer %lu: %lu bytes, and %lu", [[f name] UTF8String], [b index], e ? [e encodedLength] : 0, [b bufferDataSize]);
        argument_encoders++;
    }
}
/* The function with 0 for all its constants. Apple's compiler makes it from the library: NULL if it can't be reached */
static id constants(id l, id f, NSError **e) {
    const id values = make_descriptor("MTLFunctionConstantValues");
    NSArray *const all = [[f functionConstantsDictionary] allValues];
    const uint8_t zero[64] = {0};
    for (NSUInteger i = 0; i < [all count]; i++) [values setConstantValue:zero type:[[all objectAtIndex:i] type] atIndex:[[all objectAtIndex:i] index]];
    return [[l newFunctionWithName:[f name] constantValues:values error:e] autorelease];
}
static void reflected(const char *path) {
    NSError *e = nil;
    const id l = [[device newLibraryWithURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:path]] error:&e] autorelease];
    if (!l) { printf("PIPELINES %s: %s\n", path, text(e)); return; }
    NSArray *const names = [l functionNames];
    id corners = nil;
    for (NSUInteger i = 0; i < [names count] && !corners; i++) {
        const id f = [[l newFunctionWithName:[names objectAtIndex:i]] autorelease];
        if (f && [f functionType] == MTLFunctionTypeVertex && ![[f functionConstantsDictionary] count] && ![[f vertexAttributes] count]) corners = f;
    }
    unsigned made[4] = {0}, refusals = 0, arguments = 0, special = 0, unmade = 0;
    for (NSUInteger i = 0; i < [names count]; i++) {
        void *const pool = objc_autoreleasePoolPush();
        id f = [[l newFunctionWithName:[names objectAtIndex:i]] autorelease];
        const NSUInteger type = [f functionType];
        id r = nil, p = nil;
        e = nil;
        if ([[f functionConstantsDictionary] count] && type < 4 && special < 2) { /* few: launchd writes down each one that fails, and the log is small */
            special++;
            if (!(f = constants(l, f, &e))) { static bool said; CHECK(e), unmade++; if (!said) said = true, printf("PIPELINES %s: %s\n", [[names objectAtIndex:i] UTF8String], text(e)); }
        }
        if (!f || [[f functionConstantsDictionary] count]) f = nil;
        else if (type == MTLFunctionTypeKernel && made[type] < 40) {
            p = [[device newComputePipelineStateWithFunction:f options:3 reflection:&r error:&e] autorelease];
            if (p) same(f, [r bindings], &[p astroComputePipeline]->slots), encoders(f, [r bindings]), arguments += [[r bindings] count];
        } else if (type == MTLFunctionTypeFragment && corners && made[type] < 40) {
            const id d = make_descriptor("MTLRenderPipelineDescriptor");
            [d setVertexFunction:corners], [d setFragmentFunction:f], [[[d colorAttachments] objectAtIndexedSubscript:0] setPixelFormat:80];
            p = [[device newRenderPipelineStateWithDescriptor:d options:3 reflection:&r error:&e] autorelease];
            if (p) {
                const struct g57m_render_pipeline *const c = [p astroRenderPipeline];
                same(corners, [r vertexBindings], &c->slots[0]), same(f, [r fragmentBindings], &c->slots[1]), encoders(f, [r fragmentBindings]), arguments += [[r fragmentBindings] count] + [[r vertexBindings] count];
            }
        } else { objc_autoreleasePoolPop(pool); continue; }
        if (f) {
            CHECK(!p == !!e && !p == !r, "%s: %p, %s", [[f name] UTF8String], (void *)p, text(e));
            if (p) made[type]++;
            else if (++refusals <= 2) printf("PIPELINES %.40s: %.120s\n", [[f name] UTF8String], text(e));
        }
        objc_autoreleasePoolPop(pool);
    }
    reflections += made[2] + made[3];
    printf("PIPELINES %s: %u kernels and %u fragment functions, with %u arguments in their reflection; %u refused, %u with constants, %u of them not made\n", path, made[3], made[2], arguments, refusals, special, unmade);
}

/* Source and constants go to Apple's compiler, a service that this macOS may not have. Then there has to be an error */
static void service(void) {
    NSError *e = nil;
    const id l = [[device newLibraryWithSource:@"#include <metal_stdlib>\nusing namespace metal;\nconstant uint n [[function_constant(0)]];\n"
        "kernel void seven(device uint *o [[buffer(3)]], uint i [[thread_position_in_grid]]) { o[i] = n; }\n" options:nil error:&e] autorelease];
    if (!l) { printf("PIPELINES no source here: %.60s\n", text(e)); return; }
    const id values = make_descriptor("MTLFunctionConstantValues");
    const uint32_t n = 7;
    [values setConstantValue:&n type:33 atIndex:0];
    const id f = [[l newFunctionWithName:@"seven" constantValues:values error:&e] autorelease];
    id r = nil;
    const id p = f ? [[device newComputePipelineStateWithFunction:f options:3 reflection:&r error:&e] autorelease] : nil;
    CHECK(p && [[r bindings] count] == 1 && [p astroComputePipeline]->slots.buffer_written == 8, "%s", text(e));
    printf("PIPELINES source with a constant\n");
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0), setvbuf(stderr, NULL, _IOLBF, 0);
    void *const pool = objc_autoreleasePoolPush();
    CHECK(argc > 1 && dlopen(argv[1], RTLD_NOW), "%s", dlerror());
    const Class c = objc_getClass("AstroG57Device");
    device = [[c alloc] initWithAcceleratorPort:0];
    CHECK(device);
    if (!device) return check_end("PIPELINES end");
    NSArray *(*const all)(void) = dlsym(RTLD_DEFAULT, "MTLCopyAllDevices"); /* makes Metal's list */
    void (*const add)(id) = dlsym(RTLD_DEFAULT, "MTLAddDevice"); /* as Metal takes a device: it asks for our limits, which its checks of descriptors use */
    CHECK(all && add);
    if (all && add) [all() release], add(device);
    unsigned long n = 0;
    const uint8_t *const data = getsectiondata(&_mh_execute_header, "__TEXT", "__library", &n);
    dispatch_data_t const d = dispatch_data_create(data, n, NULL, NULL);
    NSError *e = nil;
    library = [device newLibraryWithData:d error:&e], dispatch_release(d);
    CHECK(library, "%s", text(e));
    if (!library) return check_end("PIPELINES end");
    printf("PIPELINES library with %lu functions\n", [[library functionNames] count]);
    id weak = nil;
    void *const inner = objc_autoreleasePoolPush();
    objc_storeWeak(&weak, [[device newComputePipelineStateWithFunction:function("slow_add") error:NULL] autorelease]);
    CHECK(objc_loadWeak(&weak));
    objc_autoreleasePoolPop(inner);
    CHECK(!objc_loadWeak(&weak), "a pipeline is still there");
    kernels(), printf("PIPELINES kernels\n");
    drawings(), printf("PIPELINES drawings\n");
    refusal("broken", 0, "kernel broken: "), refusal("slow_add", MTLPipelineOptionFailOnBinaryArchiveMiss, "no binary archive"), refusal("slow_add", MTLPipelineOptionBindingInfo, "doesn't say what it binds");
    threads();
    for (int i = 2; i < argc; i++) reflected(argv[i]);
    CHECK(argc < 3 || reflections > 20, "only %u pipelines with reflection", reflections);
    printf("PIPELINES %u argument encoders\n", argument_encoders);
    service();
    [library release], [device release];
    objc_autoreleasePoolPop(pool);
    return check_end("PIPELINES end");
}
