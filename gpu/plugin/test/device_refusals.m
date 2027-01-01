/* SPDX-License-Identifier: MIT */
/* Every method of refusals.m is called, whatever its arguments are. A maker gives nil, with an error that has a text if it can give one, or its handler gets it; what
 * an encoder is asked for makes its command buffer fail with a reason. Linked by device.sh with classes that have nothing but the refusals */
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "fake.h"
#include "g57m_objc.h"
#include "program.h"
#include "spi/device.h"
#include "stub.h"

typedef struct objc_method *Method;
Method *class_copyMethodList(Class c, unsigned *count);
SEL method_getName(Method m);
const char *method_getTypeEncoding(Method m);
void (*method_getImplementation(Method m))(void);
id class_createInstance(Class c, size_t more), object_dispose(id o);

/* A call as the machine makes it (AAPCS64), from the method's types */
struct call { uint64_t x[8]; union { double d; float f; } v[8]; uint64_t stack[16]; unsigned xs, vs, stacks; };
typedef struct { uint64_t word[16]; } Large; /* given back by way of x8 */
static void put(struct call *c, uint64_t v) { if (c->xs < 8) c->x[c->xs++] = v; else c->stack[c->stacks++] = v; }
#define ARGUMENTS(c) c->x[0], c->x[1], c->x[2], c->x[3], c->x[4], c->x[5], c->x[6], c->x[7], c->v[0].d, c->v[1].d, c->v[2].d, c->v[3].d, c->v[4].d, c->v[5].d, c->v[6].d, c->v[7].d, \
    c->stack[0], c->stack[1], c->stack[2], c->stack[3], c->stack[4], c->stack[5], c->stack[6], c->stack[7]
#define U8 uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t
#define D8 double, double, double, double, double, double, double, double

static unsigned handled;
static bool handled_well;
static void look(id state, NSError *e) { handled++, handled_well = !state && e && [[e localizedDescription] length]; }

static const char *skip(const char *t) { while (*t && (strchr("rnNoORV", *t) || (*t >= '0' && *t <= '9') || *t == '-')) t++; return t; }
static const char *end_of(const char *t) { /* of one type */
    if (*t == '^') return end_of(skip(t + 1));
    if (*t == '@') { t += t[1] == '?' ? 2 : 1; if (*t == '"') t = strchr(t + 1, '"') + 1; if (*t == '<') t = strchr(t, '>') + 1; return t; }
    if (*t != '{') return t + 1;
    int deep = 0;
    do deep += *t == '{' ? 1 : *t == '}' ? -1 : 0, t++; while (deep);
    return t;
}
static unsigned words(const char *t, const char *end, bool *floats) { /* in a struct's members */
    unsigned n = 0;
    *floats = true;
    for (bool name = false; t < end; t++) {
        if (*t == '{') name = true; else if (*t == '=') name = false; else if (!name && *t != '}' && *t != '?') n++, *floats &= *t == 'd';
    }
    return n;
}

/* Calls it with something for each argument: an object, a pointer to objects or to zeros, 2, yes */
static void call(Method m, id on, id other) {
    const char *const name = sel_getName(method_getName(m)), *t = skip(method_getTypeEncoding(m)), *const result = t, *part = name;
    static const uint64_t zero[64];
    const id objects[4] = {other, other, other, other};
    NSError *error = nil;
    void (^const two)(id, NSError *) = ^(id s, NSError *e) { look(s, e); };
    void (^const three)(id, id, NSError *) = ^(id s, id r, NSError *e) { look(s, e); };
    struct call c = {0};
    bool floats;
    t = end_of(t);
    for (unsigned a = 0; *(t = skip(t)); a++) {
        const char *const end = end_of(t);
        if (a == 0) put(&c, (uint64_t)on);
        else if (a == 1) put(&c, (uint64_t)(void *)method_getName(m));
        else {
            if (!strncmp(part, "completionHandler:", 18)) put(&c, strstr(name, "options:") ? (uint64_t)three : (uint64_t)two);
            else if (!strncmp(part, "error:", 6) || strstr(name, "WithError:")) put(&c, (uint64_t)&error);
            else if (*t == '@') put(&c, (uint64_t)other);
            else if (*t == '^') put(&c, t[1] == '@' ? (uint64_t)objects : (uint64_t)zero);
            else if (*t == 'f') c.v[c.vs++].f = 2;
            else if (*t == 'd') c.v[c.vs++].d = 2;
            else if (*t == '{') {
                const unsigned n = words(t, end, &floats);
                if (floats && n <= 4) for (unsigned k = 0; k < n; k++) c.v[c.vs++].d = 1;
                else if (n <= 2) for (unsigned k = 0; k < n; k++) put(&c, 1);
                else put(&c, (uint64_t)zero);
            } else put(&c, strchr("BCc", *t) ? 1 : 2);
            part = strchr(part, ':') + 1;
        }
        t = end;
    }
    const unsigned before = handled;
    void (*const imp)(void) = method_getImplementation(m);
    struct call *const p = &c;
    uint64_t r = 0;
    if (*result == '{' && words(result, end_of(result), &floats) > 2) {
        const Large l = ((Large (*)(U8, D8, U8))imp)(ARGUMENTS(p));
        for (unsigned k = 0; k < words(result, end_of(result), &floats); k++) r |= l.word[k];
    } else if (*result == 'v') ((void (*)(U8, D8, U8))imp)(ARGUMENTS(p));
    else r = ((uint64_t (*)(U8, D8, U8))imp)(ARGUMENTS(p));
    if (*result == 'B' || *result == 'C' || *result == 'c') r &= 255;
    CHECK(r == 0, "-%s gives %#lx", name, (unsigned long)r);
    if (strstr(name, "error:") || strstr(name, "WithError:")) CHECK(error && [[error localizedDescription] length], "-%s gives no error", name);
    if (strstr(name, "ompletionHandler:")) CHECK(handled == before + 1 && handled_well, "-%s: %u calls of its handler", name, handled - before);
}

static bool begins(const char *s, const char *const *with) { for (; *with; with++) if (!strncmp(s, *with, strlen(*with))) return true; return false; }
static unsigned device_refuses(id d) {
    static const char *const refused[] = {"new", "functionHandle", "deserialize", "accelerationStructureSizes", "heapAcceleration", "sparseTile", "tensorSize", "validateMetal4", NULL};
    static const char *const offered[] = {"newCommandQueue", NULL};
    unsigned count, done = 0;
    Method *const list = class_copyMethodList(object_getClass(d), &count);
    for (unsigned i = 0; i < count; i++) {
        const char *const name = sel_getName(method_getName(list[i]));
        if (!begins(name, refused) || begins(name, offered)) continue;
        void *const pool = objc_autoreleasePoolPush();
        call(list[i], d, @"something"), done++;
        objc_autoreleasePoolPop(pool);
    }
    return free(list), done;
}
/* Of a class that has nothing else. Each on a command buffer of its own */
static unsigned others_refuse(id q, const char *class_name) {
    /* These only tell something, or promise nothing */
    static const char *const quiet[] = {"invalidateCompressed", "optimizeContents", "setResponsibleTaskIDs", "tileWidth", "tileHeight", "newKernelDebugInfo", NULL};
    static const char *const own[] = {"initWithQueue", "dealloc", "device", "astroCommands", NULL}; /* of the command buffer */
    const Class c = objc_getClass(class_name);
    const bool buffer = !strcmp(class_name, "AstroG57CommandBuffer"), encoder = strstr(class_name, "Encoder") != NULL;
    unsigned count, done = 0;
    Method *const list = class_copyMethodList(c, &count);
    for (unsigned i = 0; i < count; i++) {
        const char *const name = sel_getName(method_getName(list[i]));
        if (buffer && begins(name, own)) continue;
        void *const pool = objc_autoreleasePoolPush();
        const id b = [q commandBuffer], e = encoder ? [[c alloc] initWithCommandBuffer:b] : nil, on = buffer ? b : encoder ? e : class_createInstance(c, 0);
        call(list[i], on, @"something"), done++;
        if (encoder) [e endEncoding];
        const char *why = NULL;
        if (!strcmp(name, "commitWithDeadline:")) {
            [b waitUntilCompleted];
            CHECK([b status] == 5 && [b error], "-%s: status %lu", name, [b status]);
        } else if (buffer || encoder) {
            const enum g57m_error r = stub_error([b astroCommands], &why);
            CHECK(begins(name, quiet) ? !r : r == G57M_UNSUPPORTED && why && *why, "-[%s %s]: error %d, %s", class_name, name, r, why ? why : "no reason");
            [b commit], [b waitUntilCompleted];
        }
        if (encoder) [e release]; else if (!buffer) object_dispose(on);
        objc_autoreleasePoolPop(pool);
    }
    free(list);
    CHECK(done > 0, "%s refuses nothing", class_name);
    return done;
}

@interface NSObject (Refused)
- (void)setTileBuffer:(id)b offset:(NSUInteger)o atIndex:(NSUInteger)i;
- (void)setTileTextures:(const id *)t withRange:(NSRange)r;
- (void)setVertexVisibleFunctionTable:(id)t atBufferIndex:(NSUInteger)i;
- (void)setTessellationFactorBuffer:(id)b offset:(NSUInteger)o instanceStride:(NSUInteger)s;
- (void)setTessellationFactorScale:(float)s;
- (void)setVertexAmplificationCount:(NSUInteger)n viewMappings:(const void *)m;
- (void)setDepthTestMinBound:(float)a maxBound:(float)b;
- (void)setLineWidth:(float)w;
@end
/* What is so anyway may be asked for */
static void nothing_is_no_fault(id q) {
    void *const pool = objc_autoreleasePoolPush();
    const id b = [q commandBuffer], e = [[objc_getClass("AstroG57RenderEncoder") alloc] initWithCommandBuffer:b], none[2] = {nil, nil};
    [e setTileBuffer:nil offset:0 atIndex:0], [e setTileTextures:none withRange:(NSRange){0, 2}], [e setVertexVisibleFunctionTable:nil atBufferIndex:0];
    [e setTessellationFactorBuffer:nil offset:0 instanceStride:0], [e setTessellationFactorScale:1], [e setVertexAmplificationCount:1 viewMappings:NULL];
    [e setDepthTestMinBound:0 maxBound:1], [e setLineWidth:1];
    const char *why = NULL;
    CHECK(!stub_error([b astroCommands], &why), "%s", why);
    [e endEncoding], [e release], [b commit], [b waitUntilCompleted];
    CHECK([b status] == 4, "%lu", [b status]);
    objc_autoreleasePoolPop(pool);
}

int main(void) {
    void *const pool = objc_autoreleasePoolPush();
    AstroG57Device *const d = [[AstroG57Device alloc] initWithAcceleratorPort:0];
    const id q = [d newCommandQueue];
    unsigned n = device_refuses(d);
    static const char *const classes[] = {"AstroG57CommandBuffer", "AstroG57RenderEncoder", "AstroG57ComputeEncoder", "AstroG57BlitEncoder", "AstroG57ComputePipeline", "AstroG57RenderPipeline",
                                          "AstroG57Buffer", "AstroG57Texture", "AstroG57Heap"};
    for (unsigned i = 0; i < sizeof(classes) / sizeof(*classes); i++) n += others_refuse(q, classes[i]);
    nothing_is_no_fault(q);
    [q release];
    objc_autoreleasePoolPop(pool);
    fake_idle(), [d release], fake_idle();
    printf("%u methods refuse\n", n);
    return check_end("device_refusals");
}
