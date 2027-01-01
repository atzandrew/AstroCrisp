/* SPDX-License-Identifier: MIT */
/* encoders/render.m as a program calls it, with the real commands/ and resources/. There are no pixels here: each finished chain is read by the job check, the draws
 * in it are compared with what was asked for, the driver's own kernels really run (encoders_kernels.h), and a draw "counts samples" as the GPU would.
 *   encoders_render_test [NAME...] */
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* All memory that the GPU has, for the job check */
#include "kernel_access.h"
static enum g57k_result noted_memory(struct g57k *k, uint64_t address, uint64_t bytes, enum g57_kind kind, enum g57_cpu cpu, struct g57_memory_made *made);
static void noted_free(struct g57k *k, uint32_t handle);
#define g57k_memory noted_memory
#define g57k_free noted_free
#include "resources/memory.c"
#include "resources/tables.c"
#undef g57k_memory
#undef g57k_free

#include "encoders_kernels.h"
#include "encoders/render.h"
#include "fake.h"
#include "job_check.h"
#include "pipelines_air.h"
#include "program.h"
#include "spi/commands.h"
#include "spi/encoders.h"

__attribute__((weak)) void dispatch_set_target_queue(dispatch_queue_t q, dispatch_queue_t target) {}

@interface NSObject (Render)
+ (id)renderPassDescriptor;
- (void)setTexture:(id)t;
- (void)setLevel:(NSUInteger)n;
- (void)setSlice:(NSUInteger)n;
- (void)setDepthPlane:(NSUInteger)n;
- (void)setResolveTexture:(id)t;
- (void)setLoadAction:(NSUInteger)n;
- (void)setStoreAction:(NSUInteger)n;
- (void)setClearColor:(MTLClearColor)c;
- (void)setDepthResolveFilter:(NSUInteger)n;
- (void)setStencilResolveFilter:(NSUInteger)n;
- (void)setVisibilityResultBuffer:(id)b;
- (void)setVisibilityResultType:(NSInteger)t;
- (void)setRenderTargetArrayLength:(NSUInteger)n;
- (void)setLodMinClamp:(float)v;
- (void)setLodMaxClamp:(float)v;
- (void)setVertexSamplerState:(id)s lodMinClamp:(float)low lodMaxClamp:(float)high atIndex:(NSUInteger)i;
- (void)setVertexSamplerStates:(const id *)s lodMinClamps:(const float *)low lodMaxClamps:(const float *)high withRange:(NSRange)r;
- (void)setFragmentSamplerState:(id)s lodMinClamp:(float)low lodMaxClamp:(float)high atIndex:(NSUInteger)i;
- (void)setFragmentSamplerStates:(const id *)s lodMinClamps:(const float *)low lodMaxClamps:(const float *)high withRange:(NSRange)r;
- (void)setSamplerState:(id)s lodMinClamp:(float)low lodMaxClamp:(float)high atIndex:(NSUInteger)i;
- (void)setSamplerStates:(const id *)s lodMinClamps:(const float *)low lodMaxClamps:(const float *)high withRange:(NSRange)r;
- (void)setRenderTargetWidth:(NSUInteger)n;
- (void)setRenderTargetHeight:(NSUInteger)n;
- (void)setDefaultRasterSampleCount:(NSUInteger)n;
- (void)setSamplePositions:(const MTLSamplePosition *)p count:(NSUInteger)n;
+ (id)texture2DDescriptorWithPixelFormat:(NSUInteger)f width:(NSUInteger)w height:(NSUInteger)h mipmapped:(BOOL)m;
- (void)setUsage:(NSUInteger)n;
- (void)setStorageMode:(NSUInteger)n;
- (void)setTextureType:(NSUInteger)n;
- (void)setSampleCount:(NSUInteger)n;
- (void)setArrayLength:(NSUInteger)n;
- (void)setDepth:(NSUInteger)n;
- (void)setDepthCompareFunction:(NSUInteger)n;
- (void)setDepthWriteEnabled:(BOOL)y;
- (void)setStencilCompareFunction:(NSUInteger)n;
- (void)setDepthStencilPassOperation:(NSUInteger)n;
- (void)setReadMask:(uint32_t)n;
- (void)setRenderPipelineState:(id)p;
- (void)setDepthStencilState:(id)s;
- (void)setVertexBuffer:(id)b offset:(NSUInteger)o atIndex:(NSUInteger)i;
- (void)setVertexBytes:(const void *)b length:(NSUInteger)n atIndex:(NSUInteger)i;
- (void)setFragmentBuffer:(id)b offset:(NSUInteger)o atIndex:(NSUInteger)i;
- (void)setViewport:(MTLViewport)v;
- (void)setScissorRect:(MTLScissorRect)s;
- (void)setCullMode:(NSUInteger)m;
- (void)setFrontFacingWinding:(NSUInteger)w;
- (void)setTriangleFillMode:(NSUInteger)m;
- (void)setDepthClipMode:(NSUInteger)m;
- (void)setDepthBias:(float)b slopeScale:(float)s clamp:(float)c;
- (void)setStencilFrontReferenceValue:(uint32_t)f backReferenceValue:(uint32_t)b;
- (void)setBlendColorRed:(float)r green:(float)g blue:(float)b alpha:(float)a;
- (void)setVisibilityResultMode:(NSUInteger)m offset:(NSUInteger)o;
- (void)setColorStoreAction:(NSUInteger)a atIndex:(NSUInteger)i;
- (void)drawPrimitives:(NSUInteger)m vertexStart:(NSUInteger)f vertexCount:(NSUInteger)n;
- (void)drawPrimitives:(NSUInteger)m vertexStart:(NSUInteger)f vertexCount:(NSUInteger)n instanceCount:(NSUInteger)i;
- (void)drawPrimitives:(NSUInteger)m vertexStart:(NSUInteger)f vertexCount:(NSUInteger)n instanceCount:(NSUInteger)i baseInstance:(NSUInteger)b;
- (void)drawPrimitives:(NSUInteger)m indirectBuffer:(id)b indirectBufferOffset:(NSUInteger)o;
- (void)drawIndexedPrimitives:(NSUInteger)m indexCount:(NSUInteger)n indexType:(NSUInteger)t indexBuffer:(id)b indexBufferOffset:(NSUInteger)o;
- (void)drawIndexedPrimitives:(NSUInteger)m indexCount:(NSUInteger)n indexType:(NSUInteger)t indexBuffer:(id)b indexBufferOffset:(NSUInteger)o instanceCount:(NSUInteger)i baseVertex:(NSInteger)v
                   baseInstance:(NSUInteger)p;
- (void)drawIndexedPrimitives:(NSUInteger)m indexType:(NSUInteger)t indexBuffer:(id)b indexBufferOffset:(NSUInteger)o indirectBuffer:(id)i indirectBufferOffset:(NSUInteger)p;
- (void)memoryBarrierWithScope:(NSUInteger)s afterStages:(NSUInteger)a beforeStages:(NSUInteger)b;
- (void)updateFence:(id)f afterStages:(NSUInteger)s;
- (void)waitForFence:(id)f beforeStages:(NSUInteger)s;
- (void)setComputePipelineState:(id)p;
- (void)setBuffer:(id)b offset:(NSUInteger)o atIndex:(NSUInteger)i;
- (void)setBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i;
- (void)dispatchThreads:(MTLSize)n threadsPerThreadgroup:(MTLSize)g;
- (BOOL)readsDepth;
- (BOOL)writesDepth;
- (BOOL)readsStencil;
- (BOOL)writesStencil;
@end

/* ---- memory ---- */

static struct job_memory noted[4096];
static uint32_t noted_handle[4096], noted_count;
static pthread_mutex_t noted_lock = PTHREAD_MUTEX_INITIALIZER;
static enum g57k_result noted_memory(struct g57k *k, uint64_t address, uint64_t bytes, enum g57_kind kind, enum g57_cpu cpu, struct g57_memory_made *made) {
    const enum g57k_result r = g57k_memory(k, address, bytes, kind, cpu, made);
    pthread_mutex_lock(&noted_lock);
    if (r == G57K_OK) {
        if (noted_count == ARRAY_SIZE(noted)) abort();
        noted[noted_count] = (struct job_memory){.gpu = address, .size = bytes, .cpu = (const void *)(uintptr_t)made->cpu, .no_execute = kind != G57_CODE}, noted_handle[noted_count++] = made->handle;
    }
    return pthread_mutex_unlock(&noted_lock), r;
}
static void noted_free(struct g57k *k, uint32_t handle) {
    pthread_mutex_lock(&noted_lock);
    for (uint32_t i = 0; i < noted_count; i++) if (noted_handle[i] == handle) { noted[i] = noted[--noted_count], noted_handle[i] = noted_handle[noted_count]; break; }
    pthread_mutex_unlock(&noted_lock);
    g57k_free(k, handle);
}
static void *host(uint64_t gpu, uint64_t bytes) {
    for (uint32_t i = 0; i < noted_count; i++)
        if (gpu >= noted[i].gpu && gpu + bytes <= noted[i].gpu + noted[i].size) return noted[i].cpu ? (void *)(noted[i].cpu + (gpu - noted[i].gpu)) : NULL;
    return NULL;
}

/* ---- what was drawn ---- */

enum { MOST = 1 << 20 };
struct seen {
    uint64_t job, indices, tiler, counter;
    uint32_t unit, mode, index_type, count, instances, first, scissor[4];
    bool culls[2], ccw, seen;
    unsigned counts, number, compare;
    struct { uint64_t at; uint32_t bytes; } from[3]; /* the buffers with attributes, when the GPU was there */
};
static struct seen *seen;
static uint32_t by_job[2 * MOST];      /* 1 + its place in 'seen' */
static uint32_t job_place(uint64_t job) { return (uint32_t)(job / 64 * 0x9e3779b1u) % (2 * MOST); }
static uint32_t draws, units, passes;  /* of the last command buffer that was sent */
static struct g57_item item[4096];
static uint32_t ran;                   /* draws that the "GPU" has seen */
static bool tiler_wrong;
static uint64_t last_tiler;
static unsigned last_chain;

static void look(struct seen *s, const void *job) {
    const struct mali_malloc_vertex_job_packed *const p = job;
    pan_section_unpack(p, MALLOC_VERTEX_JOB, PRIMITIVE, a);
    pan_section_unpack(p, MALLOC_VERTEX_JOB, INSTANCE_COUNT, i);
    pan_section_unpack(p, MALLOC_VERTEX_JOB, INDICES, x);
    pan_section_unpack(p, MALLOC_VERTEX_JOB, TILER, t);
    pan_section_unpack(p, MALLOC_VERTEX_JOB, SCISSOR, c);
    pan_section_unpack(p, MALLOC_VERTEX_JOB, DRAW, d);
    s->mode = a.draw_mode, s->index_type = a.index_type, s->count = a.index_count, s->first = a.base_vertex_offset, s->instances = i.count, s->indices = x.address, s->tiler = t.address;
    s->scissor[0] = c.scissor_minimum_x, s->scissor[1] = c.scissor_minimum_y, s->scissor[2] = c.scissor_maximum_x + 1, s->scissor[3] = c.scissor_maximum_y + 1;
    s->culls[0] = d.flags_0.cull_front_face, s->culls[1] = d.flags_0.cull_back_face, s->ccw = d.flags_0.front_face_ccw;
    s->counts = d.flags_0.occlusion_query, s->counter = d.occlusion;
    if (d.depth_stencil) { pan_unpack((const struct mali_depth_stencil_packed *)host(d.depth_stencil, 32), DEPTH_STENCIL, z); s->compare = z.depth_function; }
}
/* On the GPU's thread: the sizes are known by now. Each draw counts 'count' samples on one core, and 1 on another */
static void attribute_buffers(struct seen *s, const void *job) {
    pan_section_unpack((const struct mali_malloc_vertex_job_packed *)job, MALLOC_VERTEX_JOB, POSITION, e);
    const struct mali_resource_packed *const table = (e.resources & 15) == 4 ? host(e.resources & ~63ull, 4 * sizeof(*table)) : NULL;
    if (!table) return;
    pan_unpack(&table[MALI_TABLE_VERTEX_BUFFER], RESOURCE, r);
    for (unsigned i = 0; i < 3 && i < r.size / sizeof(struct mali_buffer_packed); i++) {
        pan_unpack((const struct mali_buffer_packed *)host(r.address, r.size) + i, BUFFER, b);
        s->from[i].at = b.address, s->from[i].bytes = b.size;
    }
}
static void drawn(uint32_t type, uint64_t gpu, void *job) {
    static unsigned core;
    struct seen s = {0};
    if (type != MALI_JOB_TYPE_MALLOC_VERTEX) return;
    look(&s, job);
    for (uint32_t k = job_place(gpu); by_job[k]; k = (k + 1) % (2 * MOST)) {
        struct seen *const d = &seen[by_job[k] - 1];
        if (d->job == gpu) { d->count = s.count, d->instances = s.instances, d->first = s.first, d->indices = s.indices, d->seen = true; attribute_buffers(d, job); break; }
    }
    ran++;
    if (s.counts) {
        const unsigned cores = cpu_gpu.core_range;
        for (unsigned k = 0; k < 2; k++) {
            uint64_t *const to = cpu_memory(s.counter + 8 * ((core + k) % cores), 8, true);
            *to += s.counts == MALI_OCCLUSION_MODE_COUNTER ? k ? 1 : s.count : 1;
        }
        core = (core + 5) % cores;
    }
    /* the tiler goes on from where it stopped. Each chain has to begin with all of the heap */
    if (!s.tiler) return;
    struct mali_tiler_heap_packed *const h = cpu_memory(s.tiler + MALI_TILER_BYTES - 64, sizeof(*h), true);
    struct mali_tiler_heap_packed now = *h;
    pan_unpack(&now, TILER_HEAP, v);
    const unsigned chain = atomic_load(&chains_run);
    if (last_tiler != s.tiler || last_chain != chain) tiler_wrong |= v.bottom != v.base;
    last_tiler = s.tiler, last_chain = chain;
    pan_pack(&now, TILER_HEAP, w) w = v, w.bottom = v.bottom + 64;
    *h = now;
}

/* ---- a program ---- */

static id device, queue, plain, wide, writer, pair_, step;
static id encoder, commands;
enum { W = 300, H = 170, RGBA8 = 70, BGRA8 = 80, BGRA8_SRGB = 81, RGBA32U = 123, D32 = 252, S8 = 253, D32S8 = 260 };
enum { DONT, LOAD, CLEAR }; enum { STORE = 1, RESOLVE, BOTH, UNKNOWN };
enum { POINTS, LINES, LINE_STRIP, TRIANGLES, STRIP };

@interface EncodersRenderPipeline : NSObject {
@public
    struct g57m_render_pipeline *p;
    struct mali_function *f;
}
@end
@implementation EncodersRenderPipeline
- (const struct g57m_render_pipeline *)astroRenderPipeline { return p; }
- (void)dealloc {
    g57m_drop(p); /* only at the end, when all command buffers have gone */
    for (unsigned i = 0; i < 2; i++) util_dynarray_fini(&f[i].code);
    free(f), [super dealloc];
}
@end
static id render_pipeline(const char *vertex, const char *fragment, struct mali_fixed fixed, struct mali_pipeline_info info, bool writes) {
    struct mali_function *const f = calloc(2, sizeof(*f));
    struct g57m_render_pipeline *const p = calloc(1, sizeof(*p));
    const struct air v = air_of_file(vertex), a = air_of_file(fragment);
    char err[400] = "";
    uint32_t buffers = 0;
    for (unsigned i = 0; i < 31; i++) if (info.attribute[i].format) buffers |= 1u << info.attribute[i].buffer;
    if (!mali_compile_pair(&(struct mali_source){.name = vertex, .air = v.data, .size = v.size}, &(struct mali_source){.name = fragment, .air = a.data, .size = a.size}, &fixed, buffers, &f[0], &f[1],
                           err, sizeof(err))) fprintf(stderr, "%s and %s: %s\n", vertex, fragment, err), exit(1);
    f[0].info.writes_global |= writes;
    info.vertex = &f[0], info.fragment = &f[1], info.fixed = &fixed;
    if (!mali_pipeline_make(&p->pipeline, &info, &kernel_code.pool, &kernel_tables.pool)) abort();
    g57m_object_init(&p->object, pipeline_gone), p->device = astro_device(device);
    for (unsigned i = 0; i < 2; i++) p->slots[i] = (struct g57m_slots){.buffer_read = f[i].uses.buffer_read, .buffer_written = f[i].uses.buffer_written}, p->stack = MAX2(p->stack, f[i].info.tls_size);
    p->vertex_buffers = buffers, p->samples = fixed.samples, p->rasterizes = true;
    EncodersRenderPipeline *const o = [EncodersRenderPipeline new];
    free(v.data), free(a.data);
    return o->p = p, o->f = f, o;
}
static id buffer(NSUInteger bytes) { return [[device newBufferWithLength:bytes options:0] autorelease]; }
static id texture(NSUInteger format, NSUInteger w, NSUInteger h, NSUInteger samples, NSUInteger storage) {
    id d = [objc_getClass("MTLTextureDescriptor") texture2DDescriptorWithPixelFormat:format width:w height:h mipmapped:NO];
    [d setUsage:MTLTextureUsageRenderTarget], [d setStorageMode:storage];
    if (samples > 1) [d setTextureType:MTLTextureType2DMultisample], [d setSampleCount:samples];
    id t = [[device newTextureWithDescriptor:d] autorelease];
    if (!t) fprintf(stderr, "no texture with format %lu\n", (unsigned long)format), abort();
    return t;
}
static id target(NSUInteger format) { return texture(format, W, H, 1, MTLStorageModePrivate); }
static id pass(void) { return [objc_getClass("MTLRenderPassDescriptor") renderPassDescriptor]; }
static id color(id d, unsigned i) { return [[d colorAttachments] objectAtIndexedSubscript:i]; }
static void attach(id a, id t, NSUInteger load, NSUInteger store) { [a setTexture:t], [a setLoadAction:load], [a setStoreAction:store]; }
static id one_target(void) {
    id d = pass();
    return attach(color(d, 0), target(RGBA8), CLEAR, STORE), d;
}

static void send(id b) {
    struct g57m_commands *const c = [b astroCommands];
    struct g57m_device *const g = astro_device(device);
    const struct job_gpu cores = {.threads = cpu_gpu.threads, .group_threads = cpu_gpu.group_threads, .cores = cpu_gpu.core_range};
    static struct job_memory all[ARRAY_SIZE(noted) + 3];
    memcpy(all, noted, noted_count * sizeof(*all));
    uint32_t n = noted_count;
    for (unsigned i = 0; i < 3; i++) if (g->encoding->heap[i].gpu) all[n++] = (struct job_memory){.gpu = g->encoding->heap[i].gpu, .size = g->encoding->heap[i].size, .no_execute = true};
    memset(by_job, 0, sizeof(by_job));
    draws = passes = ran = 0, units = c->unit.count, tiler_wrong = false, last_tiler = 0;
    for (uint32_t u = 0; u < units; u++) {
        item[u] = VEC(c->unit, struct g57m_part_unit)[u].item, passes += item[u].kind == G57_PASS;
        for (unsigned k = 0; k < 2; k++) {
            const uint64_t chain = k ? item[u].fragment : item[u].first;
            char why[400];
            struct job_counts counts = {0};
            if (chain) CHECK(job_check(&cores, all, n, chain, k, &counts, why, sizeof(why)), "unit %u, %s: %s", u, k ? "pixels" : "jobs", why);
        }
        for (uint64_t at = item[u].first; at;) {
            const struct mali_job_header_packed *const job = host(at, 128);
            if (!job) abort();
            pan_unpack(job, JOB_HEADER, h);
            if (h.type == MALI_JOB_TYPE_MALLOC_VERTEX && draws < MOST) {
                seen[draws] = (struct seen){.job = at, .unit = u, .number = h.index};
                uint32_t k = job_place(at);
                while (by_job[k]) k = (k + 1) % (2 * MOST);
                look(&seen[draws++], job), by_job[k] = draws;
            }
            at = h.next;
        }
    }
    run_on_cpu(c), [b commit];
}
static void begin(id d) { commands = [queue commandBuffer], encoder = [commands renderCommandEncoderWithDescriptor:d], CHECK(encoder, "no encoder"); }
static void done(id b, const char *what) {
    send(b), [b waitUntilCompleted];
    NSError *const e = [b error];
    CHECK([b status] == 4 && !e, "%s: status %lu, %s", what, (unsigned long)[b status], e ? [[e localizedDescription] UTF8String] : "no error");
    CHECK(!tiler_wrong, "%s: a part began with a tiler that had drawn already", what);
}
static void end(const char *what) { [encoder endEncoding], done(commands, what); }
/* A pass with the usual things bound */
static void usual(id d) { begin(d), [encoder setRenderPipelineState:plain]; }
static void triangles(NSUInteger n) { [encoder drawPrimitives:TRIANGLES vertexStart:0 vertexCount:n]; }
/* How a unit of the command buffer names a resource: bits of enum g57_access */
static uint32_t named(id b, uint32_t unit, id resource) {
    struct g57m_commands *const c = [b astroCommands];
    const struct g57m_part_unit *const u = &VEC(c->unit, struct g57m_part_unit)[unit];
    for (uint32_t i = 0; i < u->needs; i++) if (VEC(c->need, struct g57m_need)[u->need + i].root == [resource astroResource]->root) return VEC(c->need, struct g57m_need)[u->need + i].access;
    return 0;
}

/* ---- samplers ---- */

/* Limits that come with a sampler take the place of its own, whether they are wider or narrower. Every way to bind it, in both stages and in kernels */
void *class_getInstanceVariable(Class c, const char *name);
ptrdiff_t ivar_getOffset(void *ivar);
static uint32_t handle_of(id of, const char *name, unsigned stage, unsigned index) {
    const struct g57e_bound *const b = (const void *)((const char *)of + ivar_getOffset(class_getInstanceVariable(object_getClass(of), name)));
    const uint32_t *const words = strcmp(name, "render") ? b->words : ((const struct g57e_render *)b)->bound[stage].words;
    return words[MALI_WORD_SAMPLER + index];
}
static void samplers(void) {
    static const float GIVEN[][2] = {{0, 10}, {3, 4}, {4, 9}, {1, 3}, {2, 5}}; /* wider, narrower, partly the same, and the same */
    enum { N = ARRAY_SIZE(GIVEN) };
    id d = [[objc_getClass("MTLSamplerDescriptor") new] autorelease], s;
    [d setLodMinClamp:2], [d setLodMaxClamp:5], s = [[device newSamplerStateWithDescriptor:d] autorelease];
    const uint32_t own = [s astroSampler]->handle;
    pan_unpack((const struct mali_resource_packed *)g57m_tables(astro_device(device))->entry[MALI_TABLE_SAMPLER], RESOURCE, table);
    for (unsigned way = 0; way < 3; way++) {
        commands = [queue commandBuffer], encoder = way == 2 ? [commands computeCommandEncoder] : [commands renderCommandEncoderWithDescriptor:one_target()];
        id all[N];
        float low[N], high[N];
        for (unsigned i = 0; i < N; i++) {
            all[i] = s, low[i] = GIVEN[i][0], high[i] = GIVEN[i][1];
            if (way == 0) [encoder setVertexSamplerState:s lodMinClamp:low[i] lodMaxClamp:high[i] atIndex:i];
            else if (way == 1) [encoder setFragmentSamplerState:s lodMinClamp:low[i] lodMaxClamp:high[i] atIndex:i];
            else [encoder setSamplerState:s lodMinClamp:low[i] lodMaxClamp:high[i] atIndex:i];
        }
        if (way == 0) [encoder setVertexSamplerStates:all lodMinClamps:low lodMaxClamps:high withRange:(NSRange){N, N}];
        else if (way == 1) [encoder setFragmentSamplerStates:all lodMinClamps:low lodMaxClamps:high withRange:(NSRange){N, N}];
        else [encoder setSamplerStates:all lodMinClamps:low lodMaxClamps:high withRange:(NSRange){N, N}];
        for (unsigned i = 0; i < 2 * N; i++) {
            const uint32_t h = handle_of(encoder, way == 2 ? "bound" : "render", way == 0 ? G57E_VERTEX : G57E_FRAGMENT, i);
            const struct mali_sampler_packed *const is = host(table.address + (uint64_t)(h & 0xffffff) * 32, 32);
            CHECK(h && is && (h == own) == (i % N == N - 1), "way %u, sampler %u: %#x, its own is %#x", way, i, h, own);
            if (!is) continue;
            pan_unpack(is, SAMPLER, v);
            CHECK(v.minimum_lod == low[i % N] && v.maximum_lod == high[i % N], "way %u, sampler %u: %g to %g and not %g to %g", way, i, v.minimum_lod, v.maximum_lod, low[i % N], high[i % N]);
        }
        [encoder endEncoding];
    }
}

/* ---- draws ---- */

static void plain_draws(void) {
    id index = buffer(4096), v = buffer(4096), f = buffer(64), d = one_target();
    const uint64_t at = [index astroResource]->gpu;
    usual(d), [encoder setVertexBuffer:v offset:0 atIndex:0], [encoder setFragmentBuffer:f offset:0 atIndex:0];
    [encoder drawPrimitives:TRIANGLES vertexStart:3 vertexCount:6];
    [encoder drawPrimitives:STRIP vertexStart:0 vertexCount:4 instanceCount:7];
    [encoder drawPrimitives:POINTS vertexStart:0 vertexCount:1 instanceCount:2 baseInstance:5];
    [encoder drawPrimitives:LINES vertexStart:0 vertexCount:2], [encoder drawPrimitives:LINE_STRIP vertexStart:0 vertexCount:5];
    [encoder drawIndexedPrimitives:TRIANGLES indexCount:9 indexType:0 indexBuffer:index indexBufferOffset:6];
    [encoder drawIndexedPrimitives:TRIANGLES indexCount:12 indexType:1 indexBuffer:index indexBufferOffset:8 instanceCount:3 baseVertex:-2 baseInstance:1];
    [encoder drawIndexedPrimitives:TRIANGLES indexCount:1 << 30 indexType:1 indexBuffer:index indexBufferOffset:4096 - 24]; /* more than there are */
    /* nothing to draw */
    [encoder drawIndexedPrimitives:TRIANGLES indexCount:3 indexType:0 indexBuffer:nil indexBufferOffset:0], [encoder drawIndexedPrimitives:TRIANGLES indexCount:3 indexType:0 indexBuffer:index indexBufferOffset:1 << 20];
    triangles(0), triangles(2), [encoder drawPrimitives:TRIANGLES vertexStart:0 vertexCount:3 instanceCount:0], [encoder drawPrimitives:TRIANGLES indirectBuffer:nil indirectBufferOffset:0];
    [encoder endEncoding];
    CHECK(named(commands, 0, v) == G57_READS && named(commands, 0, f) == G57_READS && named(commands, 0, index) == G57_READS, "%u, %u, %u", named(commands, 0, v), named(commands, 0, f), named(commands, 0, index));
    done(commands, "draws");
    static const struct { uint32_t mode, type, count, instances, first, at; } WANT[] = {
        {MALI_DRAW_MODE_TRIANGLES, 0, 6, 1, 3}, {MALI_DRAW_MODE_TRIANGLE_STRIP, 0, 4, 7, 0}, {MALI_DRAW_MODE_POINTS, 0, 1, 2, 0}, {MALI_DRAW_MODE_LINES, 0, 2, 1, 0}, {MALI_DRAW_MODE_LINE_STRIP, 0, 5, 1, 0},
        {MALI_DRAW_MODE_TRIANGLES, MALI_INDEX_TYPE_UINT16, 9, 1, 0, 6}, {MALI_DRAW_MODE_TRIANGLES, MALI_INDEX_TYPE_UINT32, 12, 3, -2u, 8}, {MALI_DRAW_MODE_TRIANGLES, MALI_INDEX_TYPE_UINT32, 6, 1, 0, 4096 - 24}};
    CHECK(draws == ARRAY_SIZE(WANT) && units == 1 && ran == draws, "%u draws in %u units, %u seen", draws, units, ran);
    for (uint32_t i = 0; i < draws && i < ARRAY_SIZE(WANT); i++) {
        const struct seen *const s = &seen[i];
        CHECK(s->mode == WANT[i].mode && s->index_type == WANT[i].type && s->count == WANT[i].count && s->instances == WANT[i].instances && s->first == WANT[i].first &&
              s->indices == (WANT[i].type ? at + WANT[i].at : 0), "draw %u: mode %u, type %u, %u of %u from %u at %#llx", i, s->mode, s->index_type, s->count, s->instances, s->first, (unsigned long long)s->indices);
    }
}

static void state(void) {
    usual(one_target());
    triangles(3); /* as it is at the start: all of the target */
    [encoder setViewport:(MTLViewport){10, 20, 50, 60, 0, 1}], triangles(3);
    [encoder setScissorRect:(MTLScissorRect){30, 0, 1000, 40}], triangles(3);
    [encoder setViewport:(MTLViewport){0, 0, W, H, 0, 1}], [encoder setCullMode:1], triangles(3), [encoder setCullMode:2], [encoder setFrontFacingWinding:1], triangles(3), [encoder setCullMode:0], triangles(3);
    [encoder setScissorRect:(MTLScissorRect){5, 5, ~0ul, ~0ul}], triangles(3);
    /* not to be seen at all */
    [encoder setScissorRect:(MTLScissorRect){W, 0, 10, 10}], triangles(3), [encoder setScissorRect:(MTLScissorRect){0, 0, W, H}];
    [encoder setViewport:(MTLViewport){NAN, 0, 10, 10, 0, 1}], triangles(3), [encoder setViewport:(MTLViewport){0, 0, INFINITY, 10, 0, 1}], triangles(3);
    [encoder setViewport:(MTLViewport){0, 0, 10, 10, NAN, 1}], triangles(3);
    end("state");
    static const uint32_t WANT[][7] = {{0, 0, W, H}, {10, 20, 60, 80}, {30, 20, 60, 40}, {30, 0, W, 40, 1, 0, 0}, {30, 0, W, 40, 0, 1, 1}, {30, 0, W, 40, 0, 0, 1}, {5, 5, W, H, 0, 0, 1}};
    CHECK(draws == ARRAY_SIZE(WANT), "%u draws", draws);
    for (uint32_t i = 0; i < draws && i < ARRAY_SIZE(WANT); i++) {
        const struct seen *const s = &seen[i];
        CHECK(!memcmp(s->scissor, WANT[i], 16) && s->culls[0] == WANT[i][4] && s->culls[1] == WANT[i][5] && s->ccw == WANT[i][6], "draw %u: %u %u %u %u, culls %u %u, %u", i, s->scissor[0], s->scissor[1],
              s->scissor[2], s->scissor[3], s->culls[0], s->culls[1], s->ccw);
    }
}

/* A function with attributes from three buffers: one steps with the vertex, one with each instance, one with every second instance */
static void attributes(void) {
    const struct mali_fixed one = {.samples = 1, .format = {PIPE_FORMAT_R8G8B8A8_UNORM}, .blend = {{.color_mask = 15}}};
    const struct mali_pipeline_info info = {.layout = {[1] = {24}, [4] = {8, 1, MALI_STEP_INSTANCE}, [2] = {4, 2, MALI_STEP_INSTANCE}},
        .attribute = {{PIPE_FORMAT_R32G32B32A32_FLOAT, 0, 1}, {PIPE_FORMAT_R32G32_FLOAT, 16, 1}, {PIPE_FORMAT_R32G32_FLOAT, 0, 4}, [4] = {PIPE_FORMAT_R8G8B8A8_UNORM, 0, 2}}};
    id pipeline = render_pipeline("spread", "pair", one, info, false), v = buffer(4096), shift = buffer(4096), args = buffer(64);
    const uint64_t at = [v astroResource]->gpu, to = [shift astroResource]->gpu;
    const uint32_t size = (uint32_t)[v astroResource]->bytes;
    memcpy([args contents], (uint32_t[4]){3, 2, 1, 5}, 16);
    begin(one_target()), [encoder setRenderPipelineState:pipeline];
    [encoder setVertexBuffer:v offset:48 atIndex:1], [encoder setVertexBuffer:shift offset:16 atIndex:4], [encoder setVertexBytes:"abcdefghijklmnop" length:16 atIndex:2];
    [encoder drawPrimitives:TRIANGLES vertexStart:0 vertexCount:3 instanceCount:2];
    [encoder drawPrimitives:TRIANGLES vertexStart:1 vertexCount:3 instanceCount:2 baseInstance:3];
    [encoder drawPrimitives:TRIANGLES indirectBuffer:args indirectBufferOffset:0]; /* instance 5: the third buffer has no more for it */
    [encoder setVertexBuffer:nil offset:0 atIndex:4], triangles(3);
    [encoder endEncoding];
    CHECK(named(commands, 0, v) == G57_READS && named(commands, 0, shift) == G57_READS, "%u, %u", named(commands, 0, v), named(commands, 0, shift));
    done(commands, "attributes");
    static const uint32_t FIRST[] = {0, 3, 5, 0};
    CHECK(draws == 4 && ran == 4, "%u draws", draws);
    for (unsigned i = 0; i < draws && i < 4; i++) {
        const struct seen *const s = &seen[i];
        const uint32_t skip = 8 * FIRST[i], tint = 4 * FIRST[i];
        CHECK(s->from[0].at == at + 48 && s->from[0].bytes == size - 48, "draw %u: %#llx, %u bytes", i, (unsigned long long)s->from[0].at, s->from[0].bytes);
        CHECK(i == 3 ? !s->from[1].at && !s->from[1].bytes : s->from[1].at == to + 16 + skip && s->from[1].bytes == size - 16 - skip, "draw %u, for each instance: %#llx, %u bytes", i, (unsigned long long)s->from[1].at, s->from[1].bytes);
        CHECK(s->from[2].bytes == (tint < 16 ? 16 - tint : 0) && (!s->from[2].bytes || s->from[2].at == seen[0].from[2].at + tint), "draw %u, for two instances: %#llx, %u bytes", i, (unsigned long long)s->from[2].at, s->from[2].bytes);
    }
    [pipeline release];
}

static void indirect(void) {
    enum { N = 40 };
    id from = buffer(N * 20), index = buffer(4096), seed = buffer(N * 20);
    uint32_t *const a = [seed contents];
    for (uint32_t i = 0; i < N; i++) { /* every other one with indices. Number 5 draws nothing */
        const uint32_t indexed[5] = {3 * i + 3, i + 1, i, 100 - i, 2}, direct[5] = {3 * i + 3, i == 5 ? 0 : i + 2, 7, 1, 0};
        memcpy(a + 5 * i, i % 2 ? direct : indexed, 20);
    }
    /* a kernel makes the numbers: a wait or a range that is forgotten shows */
    const uint32_t zero = 0;
    commands = [queue commandBuffer];
    id k = [commands computeCommandEncoder];
    for (uint32_t i = 0; i < N * 5; i++) ((uint32_t *)[from contents])[i] = a[i] - 1;
    [k setComputePipelineState:step], [k setBuffer:from offset:0 atIndex:0], [k setBytes:&zero length:4 atIndex:1];
    [k dispatchThreads:(MTLSize){N * 5, 1, 1} threadsPerThreadgroup:(MTLSize){64, 1, 1}], [k endEncoding];
    encoder = [commands renderCommandEncoderWithDescriptor:one_target()], [encoder setRenderPipelineState:wide];
    for (uint32_t i = 0; i < N; i++) {
        if (i % 2) [encoder drawPrimitives:TRIANGLES indirectBuffer:from indirectBufferOffset:20 * i];
        else [encoder drawIndexedPrimitives:TRIANGLES indexType:0 indexBuffer:index indexBufferOffset:4 indirectBuffer:from indirectBufferOffset:20 * i];
    }
    end("indirect draws");
    const uint32_t *const now = [from contents];
    for (uint32_t i = 0; i < N * 5; i++) CHECK(now[i] == 3 * (a[i] - 1), "the kernel: number %u is %u", i, now[i]);
    CHECK(draws == N && units == 2 && ran <= N, "%u draws in %u units, %u ran", draws, units, ran);
    for (uint32_t i = 0; i < draws; i++) {
        const struct seen *const s = &seen[i];
        const uint32_t *const n = now + 5 * i;
        if (!s->seen) { CHECK(!n[0] || !n[1], "draw %u was forgotten", i); continue; }
        CHECK(s->count == n[0] && s->instances == n[1], "draw %u: %u of %u", i, s->count, s->instances);
        if (i % 2) CHECK(s->first == n[2], "draw %u: from %u", i, s->first);
        else CHECK(s->first == n[3] && s->indices == [index astroResource]->gpu + 4 + 2 * n[2], "draw %u: from %u, indices at %#llx", i, s->first, (unsigned long long)s->indices);
    }
}

/* ---- targets ---- */

static const char *failed(id b) {
    [b commit], [b waitUntilCompleted];
    NSError *const e = [b error];
    return [b status] == 5 && e ? [[e localizedDescription] UTF8String] : NULL;
}
static void refused(void) {
    static const char *const WHAT[] = {"several layers", "a level too far", "a slice too far", "a depth format as a colour", "a colour as depth", "a colour as stencil", "different samples", "a resolve into another format",
                                       "a resolve that is too small", "no targets and no size", "two samples", "positions for two samples", "no pipeline", "a pipeline for other samples", "a pipeline for another format", "a mode of 5",
                                       "indices of 8 bits", "an index offset of 1", "an indirect offset of 2", "an indirect draw past the end", "a place for samples past the end", "a place for samples at 4", "33 bits",
                                       "the stencil of the nearest sample", "3D without that plane"};
    static const char *const REASON[12] = {"several layers", "level", "slice", "something else", "something else", "something else", "different numbers", "resolved into", "resolved into", "size", "only 1 or 4 samples", "positions for another number"};
    for (unsigned i = 0; i < ARRAY_SIZE(WHAT); i++) {
        id d = one_target(), a = color(d, 0), b = buffer(64);
        bool draw = i >= 13;
        switch (i) {
        case 0: [d setRenderTargetArrayLength:2]; break;
        case 1: [a setLevel:1]; break;
        case 2: [a setSlice:1]; break;
        case 3: [a setTexture:target(D32)]; break;
        case 4: [[d depthAttachment] setTexture:target(RGBA8)]; break;
        case 5: [[d stencilAttachment] setTexture:target(D32)]; break;
        case 6: attach(color(d, 1), texture(RGBA8, W, H, 4, 2), CLEAR, STORE); break;
        case 7: [a setTexture:texture(RGBA8, W, H, 4, 2)], [a setResolveTexture:target(BGRA8)], [a setStoreAction:RESOLVE]; break;
        case 8: [a setTexture:texture(RGBA8, W, H, 4, 2)], [a setResolveTexture:texture(RGBA8, W, H - 1, 1, 2)], [a setStoreAction:RESOLVE]; break;
        case 9: [a setTexture:nil]; break;
        case 10: [a setTexture:nil], [d setRenderTargetWidth:8], [d setRenderTargetHeight:8], [d setDefaultRasterSampleCount:2]; break;
        case 11: [d setSamplePositions:(const MTLSamplePosition[]){{0, 0}, {0.5, 0.5}} count:2]; break;
        case 13: [a setTexture:texture(RGBA8, W, H, 4, 2)]; break;
        case 14: [a setTexture:target(BGRA8)]; break;
        case 23: [[d depthAttachment] setTexture:texture(D32S8, W, H, 4, 2)], [[d stencilAttachment] setTexture:texture(D32S8, W, H, 4, 2)], [[d stencilAttachment] setResolveTexture:target(D32S8)],
                 [[d depthAttachment] setDepthResolveFilter:1], [[d stencilAttachment] setStencilResolveFilter:1], [a setTexture:nil]; break;
        case 24: [a setDepthPlane:1]; break;
        default: break;
        }
        if (i == 20 || i == 21) [d setVisibilityResultBuffer:b];
        begin(d);
        if (draw) [encoder setRenderPipelineState:plain];
        if (i < 12) { /* the pass itself is wrong, and no draw is needed for that */
            [encoder endEncoding];
            const char *const why = failed(commands);
            CHECK(why && strstr(why, REASON[i]), "%s: %s", WHAT[i], why ? why : "was taken");
            continue;
        }
        switch (i) {
        case 15: [encoder drawPrimitives:5 vertexStart:0 vertexCount:3]; break;
        case 16: [encoder drawIndexedPrimitives:TRIANGLES indexCount:3 indexType:2 indexBuffer:b indexBufferOffset:0]; break;
        case 17: [encoder drawIndexedPrimitives:TRIANGLES indexCount:3 indexType:0 indexBuffer:b indexBufferOffset:1]; break;
        case 18: [encoder drawPrimitives:TRIANGLES indirectBuffer:b indirectBufferOffset:2]; break;
        case 19: [encoder drawPrimitives:TRIANGLES indirectBuffer:b indirectBufferOffset:[b astroResource]->bytes - 12]; break;
        case 20: [encoder setVisibilityResultMode:2 offset:[b astroResource]->bytes]; break;
        case 21: [encoder setVisibilityResultMode:2 offset:4]; break;
        case 22: [encoder drawPrimitives:TRIANGLES vertexStart:0 vertexCount:1ull << 32]; break;
        default: triangles(3);
        }
        /* and then nothing matters any more */
        [encoder setVertexBytes:"abcd" length:4 atIndex:3], [encoder setVisibilityResultMode:1 offset:0], triangles(3), [encoder memoryBarrierWithScope:1 afterStages:2 beforeStages:1], triangles(3);
        [encoder endEncoding];
        const char *const why = failed(commands);
        CHECK(why, "%s was taken", WHAT[i]);
    }
}

/* What the descriptor becomes, seen from C */
static struct g57e_render *rendering(id b) {
    struct g57e_render *const r = calloc(1, sizeof(*r));
    return g57e_render_begin(r, [b astroCommands], 0), r;
}
static void targets(void) {
    static const double C[4] = {0.25, 300, -5, 1};
    void *const pool = objc_autoreleasePoolPush();
    id b = [queue commandBuffer];
    struct g57e_render *r = rendering(b);
    id desc = [objc_getClass("MTLTextureDescriptor") texture2DDescriptorWithPixelFormat:BGRA8 width:64 height:32 mipmapped:YES];
    [desc setUsage:MTLTextureUsageRenderTarget | MTLTextureUsagePixelFormatView], [desc setStorageMode:2], [desc setTextureType:MTLTextureType2DArray], [desc setArrayLength:5];
    id layers = [[device newTextureWithDescriptor:desc] autorelease], srgb = [[layers newTextureViewWithPixelFormat:BGRA8_SRGB] autorelease];
    struct mali_pass *const p = &r->pass;
    g57e_render_target(r, 2, astro_texture(srgb), (struct g57e_place){2, 3, 0}, CLEAR, C, 0);
    CHECK(p->targets == 3 && r->there == 4 && p->width == 16 && p->height == 8 && p->target[2].level == 2 && p->target[2].layer == 3, "%u targets, %u x %u, level %u, layer %u", p->targets, p->width, p->height,
          p->target[2].level, p->target[2].layer);
    CHECK(p->target[2].texture.format == PIPE_FORMAT_B8G8R8A8_SRGB && p->target[2].clear && p->target[2].store && !p->target[2].load && p->target[2].color[0] == 0.25f, "format %u", p->target[2].texture.format);
    [desc setTextureType:MTLTextureType3D], [desc setArrayLength:1], [desc setDepth:8];
    id volume = [[device newTextureWithDescriptor:desc] autorelease];
    g57e_render_target(r, 0, astro_texture(volume), (struct g57e_place){1, 0, 3}, LOAD, C, 0);
    CHECK(g57e_good(&r->e) && p->target[0].layer == 3 && p->target[0].load && !p->target[0].clear && p->width == 16, "layer %u", p->target[0].layer);
    g57e_render_store(r, 0, DONT), CHECK(!p->target[0].store), g57e_render_store(r, 0, UNKNOWN), CHECK(p->target[0].store), g57e_render_store(r, 2, RESOLVE), CHECK(!p->target[2].store && !p->target[2].resolved);
    g57e_render_target(r, 1, astro_texture(volume), (struct g57e_place){1, 0, 4}, LOAD, C, 0), CHECK(!g57e_good(&r->e), "a plane that isn't there");
    g57e_render_end(r), free(r);

    /* whole numbers, and both halves of one texture */
    r = rendering([queue commandBuffer]);
    id both = target(D32S8);
    g57e_render_target(r, 0, astro_texture(target(RGBA32U)), (struct g57e_place){0}, CLEAR, C, 0);
    uint32_t whole[4];
    memcpy(whole, r->pass.target[0].color, 16), CHECK(whole[0] == 0 && whole[1] == 300 && whole[2] == 0 && whole[3] == 1, "%u %u %u %u", whole[0], whole[1], whole[2], whole[3]);
    g57e_render_target(r, G57E_DEPTH, astro_texture(both), (struct g57e_place){0}, CLEAR, (const double[4]){0.5}, 0);
    g57e_render_target(r, G57E_STENCIL, astro_texture(both), (struct g57e_place){0}, CLEAR, (const double[4]){0}, 0x1ff);
    CHECK(r->pass.depth.color[0] == 0.5f && r->pass.stencil.stencil == 255 && r->pass.depth.texture.format == PIPE_FORMAT_Z32_FLOAT && r->pass.stencil.texture.format == PIPE_FORMAT_S8_UINT);
    CHECK(r->pass.stencil.pixels == astro_texture(both)->stencil_pixels && r->pass.depth.pixels == astro_texture(both)->pixels);
    g57e_render_start(r, 100, 1000), CHECK(r->started && r->pass.width == 100 && r->pass.height == H, "%u x %u", r->pass.width, r->pass.height);
    g57e_render_end(r), free(r);
    float s[4];
    g57e_clear_color(s, PIPE_FORMAT_R8_SINT, C), memcpy(whole, s, 16), CHECK((int32_t)whole[2] == -5 && whole[1] == 300, "%d", (int32_t)whole[2]);
    objc_autoreleasePoolPop(pool);
}

/* Where the first pass takes its samples, in 256ths of a pixel */
static const uint16_t *places(void) {
    const struct mali_fragment_job_packed *const job = units ? host(item[0].fragment, 64) : NULL;
    if (!job) return NULL;
    pan_section_unpack(job, FRAGMENT_JOB, PAYLOAD, f);
    const struct mali_framebuffer_packed *const buffer = host(f.framebuffer & ~63ull, sizeof(*buffer));
    if (!buffer) return NULL;
    pan_section_unpack(buffer, FRAMEBUFFER, PARAMETERS, p);
    return host(p.sample_locations, 16);
}
static void passes_only(void) {
    /* a clear needs no draw; what only loads and stores needs nothing */
    begin(one_target()), end("a clear"), CHECK(units == 1 && passes == 1 && !item[0].first && item[0].fragment && !item[0].heap, "%u units", units);
    id d = one_target();
    [color(d, 0) setLoadAction:LOAD], begin(d), end("nothing"), CHECK(units == 0, "%u units", units);
    /* the store action comes late: no clear is needed then */
    d = one_target(), [color(d, 0) setStoreAction:UNKNOWN], begin(d), [encoder setColorStoreAction:DONT atIndex:0], end("not stored"), CHECK(units == 0, "%u units", units);
    d = one_target(), [color(d, 0) setStoreAction:UNKNOWN], begin(d), [encoder setColorStoreAction:STORE atIndex:0], [encoder setColorStoreAction:STORE atIndex:8], end("stored"), CHECK(units == 1, "%u units", units);
    /* samples become one each: in one job, or in two if they are kept as well */
    for (unsigned both = 0; both < 2; both++) {
        d = pass(), attach(color(d, 0), texture(RGBA8, W, H, 4, both ? 2 : 3), CLEAR, both ? BOTH : RESOLVE), [color(d, 0) setResolveTexture:target(RGBA8)];
        begin(d), end("a resolve");
        CHECK(units == 1 && passes == 1, "%u units", units);
    }
    /* without targets, and all kinds at once */
    d = pass(), [d setRenderTargetWidth:40], [d setRenderTargetHeight:30], usual(d), triangles(3), end("no targets");
    CHECK(draws == 1 && seen[0].scissor[2] == 40 && seen[0].scissor[3] == 30, "%u draws, %u x %u", draws, seen[0].scissor[2], seen[0].scissor[3]);
    /* four samples without targets, and the usual places said by the program. Others the chip does not have */
    d = pass(), [d setRenderTargetWidth:40], [d setRenderTargetHeight:30], [d setDefaultRasterSampleCount:4];
    [d setSamplePositions:(const MTLSamplePosition[]){{.375, .125}, {.875, .375}, {.125, .625}, {.625, .875}} count:4];
    begin(d), [encoder setRenderPipelineState:pair_], triangles(3), end("no targets, the usual places");
    const uint16_t *const place = places();
    CHECK(draws == 1 && place && !memcmp(place, (const uint16_t[8]){96, 32, 224, 96, 32, 160, 160, 224}, 16), "%u draws, %u %u, %u %u, %u %u, %u %u", draws, place ? place[0] : 0, place ? place[1] : 0, place ? place[2] : 0,
          place ? place[3] : 0, place ? place[4] : 0, place ? place[5] : 0, place ? place[6] : 0, place ? place[7] : 0);
    d = pass(), [d setRenderTargetWidth:40], [d setRenderTargetHeight:30], [d setDefaultRasterSampleCount:4];
    [d setSamplePositions:(const MTLSamplePosition[]){{.375, .125}, {.875, .375}, {.125, .625}, {.625, .75}} count:4];
    begin(d), [encoder endEncoding];
    const char *const why = failed(commands);
    CHECK(why && strstr(why, "own places"), "own places: %s", why ? why : "were taken");
    d = pass();
    id z = target(D32S8);
    for (unsigned i = 0; i < 8; i++) attach(color(d, i), target(RGBA8), i % 3, STORE);
    attach([d depthAttachment], z, CLEAR, STORE), attach([d stencilAttachment], z, LOAD, STORE), usual(d), triangles(3), end("ten targets");
    CHECK(units == 1 && item[0].heap, "%u units", units);
    /* fences alone are worth a unit, and only one */
    id f = [[device newFence] autorelease];
    d = one_target(), [color(d, 0) setLoadAction:LOAD], begin(d), [encoder updateFence:f afterStages:2], end("a fence"), CHECK(units == 1 && !passes, "%u units", units);
    begin(one_target()), [encoder waitForFence:f beforeStages:1], [encoder updateFence:f afterStages:2], end("fences and a pass"), CHECK(units == 1 && passes == 1, "%u units, %u passes", units, passes);
}

static void missing_targets(void) { /* the pipeline writes one that the pass doesn't have, or the other way round */
    id d = pass();
    attach(color(d, 1), target(BGRA8), CLEAR, STORE), usual(d), triangles(3), end("a pipeline with another target");
    CHECK(draws == 1, "%u draws", draws);
    pan_section_unpack((const struct mali_malloc_vertex_job_packed *)host(seen[0].job, 128), MALLOC_VERTEX_JOB, DRAW, v);
    CHECK(v.flags_1.render_target_mask == 0 && !v.flags_0.allow_forward_pixel_to_kill, "targets %#x", v.flags_1.render_target_mask);
}

static void depth_states(void) {
    id d = [objc_getClass("MTLDepthStencilDescriptor") new], s = [[device newDepthStencilStateWithDescriptor:d] autorelease];
    CHECK(s && ![s readsDepth] && ![s writesDepth] && ![s readsStencil] && ![s writesStencil]);
    const struct mali_depth *z = &[s astroDepthState]->depth;
    CHECK(z->compare == 7 && !z->write && !z->stencil);
    [d setDepthCompareFunction:1], [d setDepthWriteEnabled:YES], [[d backFaceStencil] setStencilCompareFunction:2], [[d backFaceStencil] setDepthStencilPassOperation:6], [[d backFaceStencil] setReadMask:0x1234];
    s = [[device newDepthStencilStateWithDescriptor:d] autorelease], z = &[s astroDepthState]->depth;
    CHECK([s readsDepth] && [s writesDepth] && [s readsStencil] && [s writesStencil]);
    CHECK(z->compare == 1 && z->write && z->stencil && z->front.compare == 7 && z->back.compare == 2 && z->back.pass == 6 && z->back.read == 0x34 && z->back.write == 255 && !z->back.fail);
    const struct g57m_depth_state *const all = [s astroDepthState];
    CHECK(g57e_depth_for(all, true, true) == z && !g57e_depth_for(all, false, false) && !g57e_depth_for(NULL, true, true));
    CHECK(!g57e_depth_for(all, true, false)->stencil && g57e_depth_for(all, true, false)->compare == 1);
    CHECK(g57e_depth_for(all, false, true)->stencil && g57e_depth_for(all, false, true)->compare == 7 && !g57e_depth_for(all, false, true)->write);
    [d setDepthCompareFunction:8], CHECK(![device newDepthStencilStateWithDescriptor:d], "compare function 8");
    CHECK(![device newDepthStencilStateWithDescriptor:nil]);
    /* and in a pass, where the program lets go of it */
    id p = one_target();
    attach([p depthAttachment], target(D32), CLEAR, DONT), [d setDepthCompareFunction:3];
    usual(p);
    for (unsigned i = 0; i < 20; i++) {
        [d setDepthCompareFunction:1 + i % 6]; /* the next one may well get the memory of this one */
        id own = [device newDepthStencilStateWithDescriptor:d];
        [encoder setDepthStencilState:own], [encoder setStencilFrontReferenceValue:i backReferenceValue:2], [encoder setDepthBias:1 slopeScale:2 clamp:0], [own release];
        [d setDepthCompareFunction:7], own = [device newDepthStencilStateWithDescriptor:d], triangles(3), [own release];
    }
    [encoder setDepthStencilState:nil], triangles(3), end("depth"), CHECK(draws == 21, "%u draws", draws);
    for (unsigned i = 0; i < 20 && i < draws; i++) CHECK(seen[i].compare == 1 + i % 6, "draw %u compares with %u", i, seen[i].compare);
    [d release];
}

/* ---- samples ---- */

static uint64_t *results(id b) { return [b contents]; }
static void visibility(void) {
    enum { N = 50 };
    for (unsigned adds = 0; adds < 2; adds++) {
        id b = buffer(1024), d = one_target();
        for (unsigned i = 0; i < 128; i++) results(b)[i] = 1000 + i;
        [d setVisibilityResultBuffer:b], [d setVisibilityResultType:adds], usual(d);
        triangles(300); /* not counted */
        for (unsigned i = 0; i < N; i++) [encoder setVisibilityResultMode:2 offset:8 * i], triangles(3 * i + 3), triangles(6);
        [encoder setVisibilityResultMode:0 offset:0], triangles(300);
        [encoder setVisibilityResultMode:2 offset:8 * 7], triangles(9); /* once more */
        [encoder setVisibilityResultMode:2 offset:8 * 60];              /* nothing is drawn */
        [encoder setVisibilityResultMode:1 offset:8 * 61], triangles(3);
        [encoder endEncoding];
        CHECK(named(commands, [commands astroCommands]->unit.count - 1, b) & G57_WRITES);
        done(commands, "samples");
        CHECK(units == 2 && passes == 1, "%u units", units);
        for (unsigned i = 0; i < 128; i++) {
            const uint64_t before = 1000 + i, counted = i < N ? 3 * i + 3 + 1 + 7 + (i == 7 ? 10 : 0) : 0;
            const bool there = i < N || i == 60;
            if (i == 61) CHECK(results(b)[i] && results(b)[i] != (adds ? before : 0), "a place that is only yes or no: %llu", (unsigned long long)results(b)[i]);
            else CHECK(results(b)[i] == (there ? counted + (adds ? before : 0) : before), "place %u: %llu", i, (unsigned long long)results(b)[i]);
        }
    }
    id d = one_target();
    usual(d), [encoder setVisibilityResultMode:2 offset:0], triangles(3), end("no buffer for samples"), CHECK(units == 1 && !seen[0].counts, "%u units", units);
}

/* ---- parts ---- */

static void parts(void) {
    /* 16 bytes and the varyings for each vertex: 20 draws of 2,000,000 are more than the tiler has */
    enum { N = 60, BIG = 2000001 };
    id b = buffer(1024), d = pass(), many = texture(RGBA8, W, H, 4, 3), z = texture(D32S8, W, H, 4, 3);
    attach(color(d, 0), many, CLEAR, RESOLVE), [color(d, 0) setResolveTexture:target(RGBA8)];
    attach([d depthAttachment], z, CLEAR, DONT), attach([d stencilAttachment], z, CLEAR, DONT), [d setVisibilityResultBuffer:b];
    begin(d), [encoder setRenderPipelineState:pair_], [encoder setVisibilityResultMode:2 offset:0];
    for (unsigned i = 0; i < N; i++) triangles(BIG);
    end("a pass in parts");
    CHECK(passes > 2 && passes < 10 && units == passes + 1 && draws == N && ran == N, "%u passes, %u units, %u draws", passes, units, draws);
    CHECK(results(b)[0] == N * (BIG + 1ull), "%llu samples over all parts", (unsigned long long)results(b)[0]);
    for (uint32_t i = 1; i < draws; i++) CHECK(seen[i].unit >= seen[i - 1].unit && seen[i].scissor[2] == W, "draw %u is in part %u", i, seen[i].unit);

    /* memoryless targets have got memory, and all is loaded again */
    void *const pool = objc_autoreleasePoolPush();
    struct g57e_render *const r = rendering([queue commandBuffer]);
    g57e_render_target(r, 0, astro_texture(many), (struct g57e_place){0}, CLEAR, (const double[4]){0}, 0), g57e_render_target(r, G57E_DEPTH, astro_texture(z), (struct g57e_place){0}, CLEAR, (const double[4]){1}, 0);
    g57e_render_store(r, 0, DONT), g57e_render_store(r, G57E_DEPTH, STORE), g57e_render_start(r, 0, 0);
    CHECK(!r->pass.depth.store && r->memoryless == (1 | 1 << G57E_DEPTH), "memoryless: %#x", r->memoryless);
    g57e_render_pipeline(r, ((EncodersRenderPipeline *)pair_)->p);
    const struct g57e_vertices v = {.mode = TRIANGLES, .count = 3, .instances = 1};
    g57e_render_barrier(r, true), g57e_render_draw(r, &v), CHECK(r->e.units == 0, "cut before anything was drawn");
    g57e_render_barrier(r, true), CHECK(r->e.units == 0, "cut without a draw behind it"), g57e_render_draw(r, &v);
    CHECK(r->e.units == 1 && !r->memoryless && r->pass.target[0].load && !r->pass.target[0].clear && !r->pass.target[0].store && r->pass.target[0].pixels > 4096 && r->pass.depth.load &&
          r->pass.depth.pixels != r->pass.target[0].pixels, "%u units", r->e.units);
    g57e_render_draw(r, &v), CHECK(r->e.units == 1, "%u units", r->e.units);
    g57e_render_end(r), free(r);
    objc_autoreleasePoolPop(pool);
}

static void barriers(void) {
    id d = one_target();
    begin(d), [encoder setRenderPipelineState:writer];
    for (unsigned i = 0; i < 3; i++) triangles(3), triangles(3), [encoder memoryBarrierWithScope:1 afterStages:1 beforeStages:1];
    triangles(3), [encoder memoryBarrierWithScope:1 afterStages:1 beforeStages:2], triangles(3);
    end("barriers between vertices"), CHECK(units == 1 && draws == 8, "%u units, %u draws", units, draws);
    for (uint32_t i = 0; i < draws; i++) CHECK(seen[i].number, "draw %u has no number", i);
    usual(one_target()), triangles(3), triangles(3), [encoder memoryBarrierWithScope:1 afterStages:2 beforeStages:1], triangles(3), [encoder memoryBarrierWithScope:1 afterStages:2 beforeStages:2];
    end("a barrier behind pixels"), CHECK(units == 2 && seen[1].unit == 0 && seen[2].unit == 1, "%u units", units);
}

/* ---- several encoders ---- */

struct job { id encoder; unsigned number, draws; enum { PLAIN, INDIRECT, WRITES, LARGE, SPLITS } kind; id arguments; };
static void *draw_some(void *argument) {
    struct job *const j = argument;
    void *const pool = objc_autoreleasePoolPush();
    [j->encoder setRenderPipelineState:j->kind == WRITES ? writer : plain];
    for (unsigned i = 0; i < j->draws; i++) {
        /* which draw it is stands in its first vertex */
        const NSUInteger first = j->number * 10000 + i;
        if (j->kind == INDIRECT) [j->encoder drawPrimitives:TRIANGLES indirectBuffer:j->arguments indirectBufferOffset:0];
        else [j->encoder drawPrimitives:TRIANGLES vertexStart:first vertexCount:j->kind == LARGE ? 3000000 : 3];
        if (j->kind == WRITES && i % 5 == 4) [j->encoder memoryBarrierWithScope:1 afterStages:1 beforeStages:1];
        if (j->kind == SPLITS && i == 1) [j->encoder memoryBarrierWithScope:1 afterStages:2 beforeStages:1];
    }
    [j->encoder endEncoding];
    return objc_autoreleasePoolPop(pool), NULL;
}
static void team(const char *what, unsigned encoders, unsigned threads, const struct job *kinds, unsigned n, uint32_t least, uint32_t most) {
    static struct job job[256];
    pthread_t t[8];
    id d = one_target(), from = buffer(16);
    uint32_t total = 0;
    memcpy([from contents], (const uint32_t[4]){6, 2, 77, 0}, 16);
    commands = [queue commandBuffer];
    id all = [commands parallelRenderCommandEncoderWithDescriptor:d];
    for (unsigned i = 0; i < encoders; i++) job[i] = kinds[i % n], job[i].encoder = [all renderCommandEncoder], job[i].number = i, job[i].arguments = from, total += job[i].draws;
    for (unsigned i = 0; i < encoders; i += threads) { /* the last one first */
        for (unsigned k = 0; k < threads && i + k < encoders; k++) pthread_create(&t[k], NULL, draw_some, &job[encoders - 1 - i - k]);
        for (unsigned k = 0; k < threads && i + k < encoders; k++) pthread_join(t[k], NULL);
    }
    [all endEncoding], done(commands, what);
    CHECK(draws == total && ran == total, "%s: %u draws, %u ran, and %u were asked for", what, draws, ran, total);
    CHECK(passes >= least && passes <= most, "%s: %u parts", what, passes);
    uint32_t at = 0;
    for (unsigned i = 0; i < encoders; i++) for (unsigned k = 0; k < job[i].draws && at < draws; k++, at++) {
        const struct seen *const s = &seen[at];
        if (job[i].kind == INDIRECT) CHECK(s->count == 6 && s->instances == 2 && s->first == 77, "%s: draw %u of encoder %u: %u of %u from %u", what, k, i, s->count, s->instances, s->first);
        else CHECK(s->first == i * 10000 + k, "%s: draw %u of encoder %u has first vertex %u", what, k, i, s->first);
    }
}
static void parallel(void) {
    team("eight encoders", 8, 8, (const struct job[]){{.draws = 100}, {.draws = 0}, {.draws = 30, .kind = INDIRECT}, {.draws = 50, .kind = WRITES}}, 4, 1, 1);
    team("encoders with many numbers", 6, 3, (const struct job[]){{.draws = 3000, .kind = WRITES}, {.draws = 10}}, 2, 1, 3000);
    team("more encoders with numbers than there are numbers", 130, 8, (const struct job[]){{.draws = 2, .kind = INDIRECT}}, 1, 2, 130);
    team("large ones", 12, 4, (const struct job[]){{.draws = 3, .kind = LARGE}, {.draws = 2, .kind = INDIRECT}}, 2, 2, 12);
    team("one with a barrier behind pixels", 5, 5, (const struct job[]){{.draws = 4, .kind = SPLITS}, {.draws = 3}}, 2, 4, 4);

    /* samples of several encoders in the same place; the store action from the whole */
    id b = buffer(64), d = one_target();
    [d setVisibilityResultBuffer:b], [color(d, 0) setStoreAction:UNKNOWN], commands = [queue commandBuffer];
    id all = [commands parallelRenderCommandEncoderWithDescriptor:d], e[3], v = buffer(64);
    for (unsigned i = 0; i < 3; i++) e[i] = [all renderCommandEncoder];
    for (unsigned i = 3; i--;) {
        [e[i] setRenderPipelineState:plain], [e[i] setVertexBuffer:v offset:0 atIndex:0], [e[i] setVisibilityResultMode:2 offset:8], [e[i] drawPrimitives:TRIANGLES vertexStart:0 vertexCount:3 * i + 3];
        [e[i] setVisibilityResultMode:2 offset:16 + 8 * i], [e[i] drawPrimitives:TRIANGLES vertexStart:0 vertexCount:3], [e[i] endEncoding];
    }
    [all setColorStoreAction:STORE atIndex:0], [all endEncoding];
    CHECK(named(commands, 0, v) == G57_READS && named(commands, 0, [color(d, 0) texture]) == (G57_READS | G57_WRITES));
    done(commands, "samples of several encoders");
    CHECK(units == 2 && results(b)[1] == 3 + 6 + 9 + 3 && results(b)[2] == 4 && results(b)[3] == 4 && results(b)[4] == 4, "%u units, %llu", units, (unsigned long long)results(b)[1]);

    /* without encoders it is a clear. One that hasn't ended is a mistake, and no crash, also later */
    commands = [queue commandBuffer], all = [commands parallelRenderCommandEncoderWithDescriptor:one_target()], [all endEncoding], done(commands, "nobody draws"), CHECK(units == 1 && !draws, "%u units", units);
    commands = [queue commandBuffer], all = [commands parallelRenderCommandEncoderWithDescriptor:one_target()], encoder = [all renderCommandEncoder], [all endEncoding];
    [encoder setRenderPipelineState:plain], triangles(3), [encoder endEncoding], CHECK(failed(commands), "a pass ended before its encoder");
    CHECK(![all renderCommandEncoder], "an encoder of a pass that has ended");
}

static void many(void) {
    enum { N = 300000 };
    struct timespec a, b;
    id v = buffer(4096);
    usual(one_target());
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (unsigned i = 0; i < N; i++) [encoder setVertexBuffer:v offset:16 * (i % 200) atIndex:0], triangles(3);
    clock_gettime(CLOCK_MONOTONIC, &b);
    printf("%u draws, %.0f ns each\n", N, ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / N);
    end("many draws"), CHECK(draws == N && passes == 2 && ran == N, "%u draws in %u parts, %u ran", draws, passes, ran);
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*run)(void); } ALL[] = {{"samplers", samplers}, {"draws", plain_draws}, {"state", state}, {"attributes", attributes}, {"indirect", indirect}, {"refused", refused}, {"targets", targets}, {"passes", passes_only},
                                                                         {"missing", missing_targets}, {"depth", depth_states}, {"visibility", visibility}, {"parts", parts}, {"barriers", barriers}, {"parallel", parallel}, {"many", many}};
    void *const pool = objc_autoreleasePoolPush();
    fake_g57_set(&(struct fake_g57_settings){.newest_first = true});
    job_check_growing_tables = true, on_draw = drawn, seen = calloc(MOST, sizeof(*seen));
    device = [[AstroG57Device alloc] initWithAcceleratorPort:0];
    if (!device) return fprintf(stderr, "no device\n"), 1;
    queue = [device newCommandQueue];
    const struct mali_fixed one = {.samples = 1, .format = {PIPE_FORMAT_R8G8B8A8_UNORM}, .blend = {{.color_mask = 15}}};
    struct mali_fixed four = one;
    four.samples = 4;
    plain = render_pipeline("corner", "pair", one, (struct mali_pipeline_info){0}, false), writer = render_pipeline("corner", "pair", one, (struct mali_pipeline_info){0}, true);
    pair_ = render_pipeline("corner", "picture", four, (struct mali_pipeline_info){0}, false);
    wide = render_pipeline("corner", "picture", one, (struct mali_pipeline_info){0}, false);
    step = pipeline_object(device, k_step());
    for (unsigned i = 0; i < ARRAY_SIZE(ALL); i++) {
        bool wanted = argc < 2;
        for (int k = 1; k < argc; k++) wanted |= !strcmp(argv[k], ALL[i].name);
        if (!wanted) continue;
        void *const inner = objc_autoreleasePoolPush();
        const unsigned before = atomic_load(&checks_failed);
        ALL[i].run();
        if (atomic_load(&checks_failed) != before) fprintf(stderr, "in %s\n", ALL[i].name);
        objc_autoreleasePoolPop(inner);
    }
    encoder = commands = nil;
    [plain release], [writer release], [pair_ release], [wide release], [step release], [queue release];
    objc_autoreleasePoolPop(pool);
    fake_idle();
    static const char *const OURS[] = {"AstroG57RenderEncoder", "AstroG57ParallelEncoder", "AstroG57DepthState", "AstroG57CommandBuffer", "AstroG57Texture"};
    for (unsigned i = 0; i < ARRAY_SIZE(OURS); i++) CHECK(!fake_living(OURS[i]), "%u of %s are left", fake_living(OURS[i]), OURS[i]);
    [device release];
    return check_end("the render encoder") || fake_wrongs();
}
