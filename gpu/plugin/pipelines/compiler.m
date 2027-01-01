/* SPDX-License-Identifier: MIT */
/* The compiler object, and the way from a descriptor to a pipeline */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "air_stitch.h"
#include "classes.h"

/* ---- reflection ---- */

/* What Metal's classes for reflection read: this, and behind it up to four sections. We have one, or the whole from air_stitch.c */
struct reply {
    uint64_t magic, version;
    struct { uint64_t at, bytes; } old, unused, air, more;
};
_Static_assert(sizeof(struct reply) == 0x50, "Metal's format");

/* Every library has the reflection of its functions in it, except very old ones. NULL: this one doesn't */
static dispatch_data_t reflected(id function) {
    NSData *const own = [function reflectionData];
    const NSUInteger n = [own length];
    uint8_t *const all = n ? malloc(sizeof(struct reply) + n) : NULL;
    if (!all) return NULL;
    *(struct reply *)all = (struct reply){.magic = 0x8ef13c710, .version = 0x134b112, .air = {sizeof(struct reply), n}};
    memcpy(all + sizeof(struct reply), [own bytes], n);
    dispatch_data_t const d = dispatch_data_create(all, sizeof(struct reply) + n, NULL, NULL);
    free(all);
    return d;
}
static dispatch_data_t stitched(id function, char *why, size_t size) {
    NSData *const air = [function bitcodeData];
    void *all = NULL;
    size_t n = 0;
    if (![air length]) return snprintf(why, size, "it has no AIR"), NULL;
    if (mf_air_stitching_reflection([air bytes], [air length], [[function name] UTF8String], &all, &n, why, size)) return NULL;
    dispatch_data_t const d = dispatch_data_create(all, n, NULL, NULL);
    free(all);
    return d;
}
/* What a pipeline's functions have bound, as Metal's own class. nil: a function can't say */
static id reflection(const struct astro_wish *w, id d, id device, NSUInteger options) {
    id r = nil;
    if (w->draws) {
        id const fragment = w->request.fragment.air ? [d fragmentFunction] : nil;
        dispatch_data_t const v = reflected([d vertexFunction]), f = fragment ? reflected(fragment) : NULL;
        /* 0x1c: with the vertex descriptor, and nothing else */
        dispatch_data_t const s = [d vertexDescriptor] ? [d newSerializedVertexDataWithFlags:0x1c options:options error:NULL] : NULL;
        if (v && (f || !fragment))
            r = [[objc_getClass("MTLRenderPipelineReflection") alloc] initWithVertexData:v fragmentData:f serializedVertexDescriptor:s device:device options:options flags:0];
        if (v) dispatch_release(v);
        if (f) dispatch_release(f);
        if (s) dispatch_release(s);
    } else {
        dispatch_data_t const k = reflected([d computeFunction]), s = [d newSerializedComputeDataWithFlags:0 options:options];
        if (k) r = [[objc_getClass("MTLComputePipelineReflection") alloc] initWithSerializedData:k serializedStageInputDescriptor:s device:device options:options flags:0];
        if (k) dispatch_release(k);
        if (s) dispatch_release(s);
    }
    return [r autorelease];
}

/* ---- from a compiled function to an object ---- */

static id make(struct astro_wish *w, struct mali_binary *b, id d, id device) { /* takes 'b' */
    struct g57m_device *const g = astro_device(device);
    if (!w->draws) {
        struct g57m_compute_pipeline *const p = g57m_compute_pipeline_make(g, b, w->required);
        return p ? [[[AstroG57ComputePipeline alloc] initWithDevice:device descriptor:d pipeline:p] autorelease] : nil;
    }
    struct g57m_render_pipeline *const p = g57m_render_pipeline_make(g, b, &w->request.fixed, &w->info);
    if (!p) return nil;
    const struct pan_shader_info *const f = &p->binary->function[1].info;
    memcpy(p->color, w->color, sizeof(p->color)), p->depth = w->depth, p->stencil = w->stencil, p->rasterizes = w->rasterizes;
    p->writes_depth = p->pipeline.shades && f->fs.writes_depth, p->writes_stencil = p->pipeline.shades && f->fs.writes_stencil;
    return [[[AstroG57RenderPipeline alloc] initWithDevice:device descriptor:d pipeline:p] autorelease];
}
static NSError *failed(bool draws, id d, NSInteger code, const char *why) {
    char text[700];
    const char *const first = [[draws ? [d vertexFunction] : [d computeFunction] name] UTF8String], *const second = draws ? [[[d fragmentFunction] name] UTF8String] : NULL;
    if (!draws) snprintf(text, sizeof(text), "kernel %s: %s", first ? first : "(none)", why);
    else snprintf(text, sizeof(text), "vertex function %s, fragment function %s: %s", first ? first : "(none)", second ? second : "(none)", why);
    return astro_library_error(code, text);
}
/* 'b' NULL: 'why' says it */
static id finish(struct astro_wish *w, struct mali_binary *b, const char *why, id d, id device, NSUInteger options, id *reflects, NSError **e) {
    if (!b) return *e = failed(w->draws, d, MTLLibraryErrorCompileFailure, why), nil;
    id r = nil;
    if (options & (MTLPipelineOptionBindingInfo | MTLPipelineOptionBufferTypeInfo) && !(r = reflection(w, d, device, options)))
        return mali_binary_release(b), *e = failed(w->draws, d, MTLLibraryErrorUnsupported, "its library doesn't say what it binds, and that was asked for"), nil;
    id const p = make(w, b, d, device);
    if (!p) return *e = failed(w->draws, d, MTLLibraryErrorInternal, "no memory"), nil;
    *reflects = r;
    return p;
}

/* ---- later ---- */

/* The program's block never runs on a thread of the service: it may make more pipelines, and wait for them */
struct later {
    struct astro_wish wish; /* its request points to what is gone by then */
    id descriptor, device;
    NSUInteger options;
    astro_made handler;
    NSError *refused;
    struct mali_binary *binary;
    char why[600];
};
static void hand_over(void *context) {
    struct later *const l = context;
    void *const pool = objc_autoreleasePoolPush();
    NSError *e = l->refused;
    id r = nil, p = nil;
    if (!e) p = finish(&l->wish, l->binary, l->why, l->descriptor, l->device, l->options, &r, &e);
    l->handler(p, r, e);
    _Block_release(l->handler), [l->refused release], [l->descriptor release], [l->device release];
    free(l);
    objc_autoreleasePoolPop(pool);
}
static void compiled(void *user, struct mali_binary *b, const char *why) {
    struct later *const l = user;
    l->binary = b;
    if (!b) snprintf(l->why, sizeof(l->why), "%s", why);
    dispatch_async_f(dispatch_get_global_queue(0, 0), l, hand_over);
}

@implementation AstroG57Compiler {
    id device; /* not kept: it keeps us */
}
- (id)initWithDevice:(id)d { return (self = [super init]) ? device = d, self : nil; }

/* Takes its own copy of the descriptor: the program may change it while this runs, or use it on two threads, and looking at a list in it can already change it */
static id create(id device, id descriptor, bool draws, NSUInteger options, id *reflects, NSError **error, astro_made handler) {
    struct later *const l = calloc(1, sizeof(*l));
    NSError *e = nil;
    id p = nil, r = nil;
    if (reflects) *reflects = nil;
    if (error) *error = nil;
    if (!l) {
        e = astro_library_error(MTLLibraryErrorInternal, "no memory");
        if (handler) handler(nil, nil, e);
        else if (error) *error = e;
        return nil;
    }
    void *const pool = objc_autoreleasePoolPush();
    struct astro_wish *const w = &l->wish;
    struct mali_service *const s = astro_device(device)->pipelines->service;
    id const d = [descriptor copy];
    bool good = descriptor != nil;
    if (!good) e = astro_library_error(MTLLibraryErrorUnsupported, "there is no descriptor");
    else if ((good = [d validateWithDevice:device error:&e])) {
        if (!(good = (w->draws = draws) ? astro_wish_render(w, d) : astro_wish_compute(w, d))) e = failed(w->draws, d, MTLLibraryErrorUnsupported, w->why);
        else if (options & MTLPipelineOptionFailOnBinaryArchiveMiss) good = false, e = failed(w->draws, d, MTLLibraryErrorUnsupported, "it is in no binary archive: this driver has none");
    }
    if (!good && !e) e = astro_library_error(MTLLibraryErrorUnsupported, "the descriptor isn't valid");
    if (handler) {
        l->descriptor = d, l->device = [device retain], l->options = options, l->handler = _Block_copy(handler);
        struct astro_wish lists = {.linked = {w->linked[0], w->linked[1]}}; /* 'l' may be gone before the call is back */
        w->linked[0] = w->linked[1] = NULL;
        if (good) mali_service_start(s, &w->request, compiled, l);
        else l->refused = [e retain], dispatch_async_f(dispatch_get_global_queue(0, 0), l, hand_over);
        astro_wish_end(&lists);
        objc_autoreleasePoolPop(pool);
        return nil;
    }
    if (good) {
        struct mali_binary *const b = mali_service_wait(s, &w->request, l->why, sizeof(l->why));
        p = [finish(w, b, l->why, d, device, options, &r, &e) retain];
    }
    astro_wish_end(w), free(l), [d release];
    [r retain], [e retain];
    objc_autoreleasePoolPop(pool);
    [r autorelease], [e autorelease];
    if (reflects) *reflects = r;
    if (error && !p) *error = e;
    return p;
}
- (id)newComputePipelineStateWithDescriptor:(id)d options:(NSUInteger)o reflection:(id *)r error:(NSError **)e completionHandler:(astro_made)h {
    return create(device, d, false, o, r, e, h);
}
- (id)newRenderPipelineStateWithDescriptor:(id)d options:(NSUInteger)o reflection:(id *)r error:(NSError **)e completionHandler:(astro_made)h {
    return create(device, d, true, o, r, e, h);
}

- (void)reflectionWithFunction:(id)f options:(NSUInteger)o sync:(BOOL)s completionHandler:(astro_reflected)h {
    char why[300] = "its library doesn't say what it binds", text[500];
    dispatch_data_t const d = o & ASTRO_OPTION_STITCHING ? stitched(f, why, sizeof(why)) : reflected(f);
    if (!d) snprintf(text, sizeof(text), "%s: %s", [[f name] UTF8String] ? [[f name] UTF8String] : "?", why);
    h(d ? 0 : MTLLibraryErrorUnsupported, d, d ? nil : [NSString stringWithUTF8String:text]);
    if (d) dispatch_release(d);
}
- (void)reflectionWithFunction:(id)f options:(NSUInteger)o completionHandler:(astro_reflected)h { [self reflectionWithFunction:f options:o sync:YES completionHandler:h]; }
- (void)reflectionWithFunction:(id)f options:(NSUInteger)o sync:(BOOL)s binaryArchives:(NSArray *)a completionHandler:(astro_reflected)h {
    [self reflectionWithFunction:f options:o sync:s completionHandler:h];
}
- (void)reflectionWithFunction:(id)f options:(NSUInteger)o sync:(BOOL)s pipelineLibrary:(id)l completionHandler:(astro_reflected)h {
    [self reflectionWithFunction:f options:o sync:s completionHandler:h];
}

/* What the device class asks besides. Our cache is not Metal's */
- (NSUInteger)compilerFlags { return 0; }
- (void)unloadShaderCaches {}
- (AstroCacheStats)libraryCacheStats { return (AstroCacheStats){0, 0}; }
- (AstroCacheStats)pipelineCacheStats { return (AstroCacheStats){0, 0}; }
- (void *)getShaderCacheKeys { return NULL; }
- (void)allowLibrariesFromOtherPlatforms {}
@end

static void compiler_gone(void *compiler) { [(id)compiler release]; }
@implementation AstroG57Device (Pipelines)
- (id)compiler {
    struct g57m_pipelines *const all = g57.pipelines;
    pthread_mutex_lock(&all->lock);
    if (!all->compiler && (all->compiler = [[AstroG57Compiler alloc] initWithDevice:self])) all->compiler_gone = compiler_gone;
    id const c = all->compiler;
    pthread_mutex_unlock(&all->lock);
    return c;
}
@end
