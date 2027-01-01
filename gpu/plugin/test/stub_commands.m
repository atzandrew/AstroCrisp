/* SPDX-License-Identifier: MIT */
/* In place of commands/: see stub.h. One queue for everything, one submission after the other, no order to work out */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "g57m_objc.h"
#include "stub.h"

struct g57m_order { _Atomic uint64_t given, ended; };
struct g57m_queue { struct g57m_device *device; uint32_t handle; const volatile struct g57_queue_page *page; enum g57_priority priority; };
struct g57m_commands {
    struct g57m_queue *queue;
    bool retains;
    pthread_mutex_t lock;
    struct g57m_blocks blocks[G57M_PLACES];
    struct stub_unit *unit;
    void **kept;
    struct g57m_piece *piece;
    uint32_t units, kepts, pieces;
    enum g57m_error error;
    const char *why;
};
bool g57m_order_open(struct g57m_device *d) { return (d->order = calloc(1, sizeof(struct g57m_order))) != NULL; }
void g57m_order_close(struct g57m_device *d) { free(d->order), d->order = NULL; }
uint64_t g57m_given(struct g57m_device *d) { return atomic_load(&d->order->given); }
uint64_t g57m_ended(struct g57m_device *d) { return atomic_load(&d->order->ended); }

struct g57m_queue *stub_queue(struct g57m_device *d) {
    struct g57m_queue *const q = calloc(1, sizeof(*q));
    q->device = d, q->priority = G57_NORMAL;
    if (g57k_queue(d->kernel, q->priority, &q->handle, &q->page)) abort();
    return q;
}
void stub_queue_free(struct g57m_queue *q) { g57k_free(q->device->kernel, q->handle), free(q); }

struct g57m_commands *g57m_commands_make(struct g57m_queue *q, bool retains) {
    struct g57m_commands *const c = calloc(1, sizeof(*c));
    c->queue = q, c->retains = retains, pthread_mutex_init(&c->lock, NULL);
    for (int i = 0; i < G57M_PLACES; i++) g57m_blocks_open(&c->blocks[i], q->device, (enum g57m_place)i);
    return c;
}
struct g57m_device *g57m_commands_device(struct g57m_commands *c) { return c->queue->device; }
bool g57m_commands_retains(struct g57m_commands *c) { return c->retains; }
enum g57_priority g57m_commands_priority(struct g57m_commands *c) { return c->queue->priority; }
struct g57m_blocks *g57m_commands_blocks(struct g57m_commands *c, enum g57m_place place) { return &c->blocks[place]; }
#define ADD(list, count) (&(list = realloc(list, ((count) + 1) * sizeof(*list)))[(count)++])
bool g57m_commands_keep(struct g57m_commands *c, void *object) {
    if (!object) return true;
    pthread_mutex_lock(&c->lock);
    *ADD(c->kept, c->kepts) = g57m_keep(object);
    return pthread_mutex_unlock(&c->lock), true;
}
bool g57m_commands_bind(struct g57m_commands *c, void *object) { return !c->retains || g57m_commands_keep(c, object); }
void g57m_commands_give(struct g57m_commands *c, const struct g57m_piece *p) {
    pthread_mutex_lock(&c->lock);
    *ADD(c->piece, c->pieces) = *p;
    pthread_mutex_unlock(&c->lock);
}
void g57m_commands_give_entries(struct g57m_commands *c, uint32_t handle, uint32_t entries) { g57m_give_entries(c->queue->device, handle, entries); }
static void *copy(const void *from, size_t bytes) { return bytes ? memcpy(malloc(bytes), from, bytes) : NULL; }
bool g57m_add_unit(struct g57m_commands *c, const struct g57m_unit *u) {
    pthread_mutex_lock(&c->lock);
    *ADD(c->unit, c->units) = (struct stub_unit){u->item, copy(u->use, u->uses * sizeof(*u->use)), copy(u->fence, u->fences * sizeof(*u->fence)), u->uses, u->fences, u->encoder, u->after_last};
    return pthread_mutex_unlock(&c->lock), true;
}
bool g57m_add_event(struct g57m_commands *c, struct g57m_event *e, uint64_t value, bool signal) { return false; }
bool g57m_add_residency(struct g57m_commands *c, struct g57m_list *set) { return g57m_commands_keep(c, set); }
void g57m_commands_fail(struct g57m_commands *c, enum g57m_error error, const char *why) {
    pthread_mutex_lock(&c->lock);
    if (!c->error) c->error = error, c->why = why;
    pthread_mutex_unlock(&c->lock);
}
enum g57m_error stub_error(struct g57m_commands *c, const char **why) { return *why = c->why, c->error; }
const struct stub_unit *stub_units(struct g57m_commands *c, uint32_t *count) { return *count = c->units, c->unit; }

static void empty(struct g57m_commands *c) {
    for (uint32_t i = 0; i < c->units; i++) free(c->unit[i].use), free(c->unit[i].fence);
    for (uint32_t i = 0; i < c->kepts; i++) g57m_drop(c->kept[i]);
    for (uint32_t i = 0; i < c->pieces; i++) g57m_give_now(c->queue->device, &c->piece[i]);
    for (int i = 0; i < G57M_PLACES; i++) g57m_blocks_give_now(&c->blocks[i]);
    free(c->unit), free(c->kept), free(c->piece);
    c->unit = NULL, c->kept = NULL, c->piece = NULL, c->units = c->kepts = c->pieces = 0, c->error = G57M_NO_ERROR, c->why = NULL;
}
struct g57_record stub_run(struct g57m_commands *c) {
    struct g57m_queue *const q = c->queue;
    struct g57_record bad = {0};
    for (uint32_t i = 0; i < c->units && !c->error && !bad.result; i++) {
        const struct stub_unit *const u = &c->unit[i];
        if (!u->item.first && !u->item.fragment) continue;
        struct g57_range range[G57_RANGES];
        struct g57_surface surface[G57_SURFACES];
        uint32_t ranges = 0, surfaces = 0;
        for (uint32_t k = 0; k < u->uses; k++) {
            const struct g57m_use *const x = &u->use[k];
            const struct g57m_resource *const r = x->resource;
            uint32_t at;
            if (r->surface) {
                for (at = 0; at < surfaces && surface[at].handle != r->handle; at++) {}
                if (at == surfaces) surface[surfaces++] = (struct g57_surface){r->handle, 0};
                surface[at].access |= x->access;
            }
            if (!r->cached) continue;
            for (at = 0; at < ranges && (range[at].handle != r->handle || range[at].offset != r->offset + x->offset); at++) {}
            if (at == G57_RANGES) abort();
            const uint64_t bytes = x->bytes ? x->bytes : r->bytes - x->offset;
            if (at == ranges) range[ranges++] = (struct g57_range){r->handle, 0, r->offset + x->offset, bytes};
            range[at].access |= x->access;
            if (range[at].bytes < bytes) range[at].bytes = bytes;
        }
        struct g57k_submission s = {.head = {.queue = q->handle, .items = 1, .surfaces = surfaces, .ranges = ranges}, .item = &u->item, .surface = surface, .range = range};
        uint64_t number;
        atomic_fetch_add(&q->device->order->given, 1);
        const enum g57k_result r = g57k_submit(q->device->kernel, &s, &number);
        if (r) { bad.result = 1000 + r, bad.item = i; atomic_fetch_add(&q->device->order->ended, 1); break; }
        g57k_wait(q->device->kernel, &(struct g57_point){.timeline = q->handle, .value = number}, 1, true, ~0ull);
        bad = *(const struct g57_record *)&q->page->record[number % G57_RECORDS], bad.item = i;
        atomic_fetch_add(&q->device->order->ended, 1);
    }
    empty(c);
    return bad;
}
void stub_commands_free(struct g57m_commands *c) { empty(c), pthread_mutex_destroy(&c->lock), free(c); }

/* ---- the classes that the encoders' categories stand on ---- */

@interface AstroG57CommandQueue : _MTLCommandQueue {
@public
    struct g57m_queue *queue;
    id owner;
}
@end
@implementation AstroG57CommandQueue
- (id)initWithDevice:(id)d descriptor:(id)e { return (self = [super initWithDevice:d descriptor:e]) ? queue = stub_queue(astro_device(d)), owner = d, self : nil; }
- (id)device { return owner; }
- (void)dealloc { stub_queue_free(queue), [super dealloc]; }
- (id)commandBuffer { return [[[AstroG57CommandBuffer alloc] initWithQueue:self retainedReferences:YES] autorelease]; }
- (id)commandBufferWithUnretainedReferences { return [[[AstroG57CommandBuffer alloc] initWithQueue:self retainedReferences:NO] autorelease]; }
- (void)submitCommandBuffers:(id *)b count:(NSUInteger)n {
    for (NSUInteger i = 0; i < n; i++) {
        const char *why;
        const enum g57m_error e = stub_error([b[i] astroCommands], &why);
        [b[i] didScheduleWithStartTime:0 endTime:0 error:nil];
        const struct g57_record r = stub_run([b[i] astroCommands]);
        NSError *const error = e || r.result ? astro_command_error(1, why ? why : "the GPU stopped") : nil;
        [self commandBufferDidComplete:b[i] startTime:r.gpu_start * 13 completionTime:r.gpu_end * 13 error:error];
    }
}
@end
@implementation AstroG57CommandBuffer
- (id)initWithQueue:(id)q retainedReferences:(BOOL)r {
    return (self = [super initWithQueue:q retainedReferences:r]) ? commands = g57m_commands_make(((AstroG57CommandQueue *)q)->queue, r), self : nil;
}
- (void)dealloc { stub_commands_free(commands), [super dealloc]; }
- (id)device { return [[self commandQueue] device]; }
- (struct g57m_commands *)astroCommands { return commands; }
@end
@implementation AstroG57Device (Commands)
- (id)newCommandQueueWithDescriptor:(id)d { return [[AstroG57CommandQueue alloc] initWithDevice:self descriptor:d]; }
@end
static NSError *error_of(NSString *domain, NSInteger code, const char *text) {
    const id k = @"NSLocalizedDescription", v = [NSString stringWithUTF8String:text];
    return [NSError errorWithDomain:domain code:code userInfo:[NSDictionary dictionaryWithObjects:&v forKeys:&k count:1]];
}
NSError *astro_command_error(NSInteger code, const char *text) { return error_of(@"MTLCommandBufferErrorDomain", code, text); }
NSError *astro_library_error(NSInteger code, const char *text) { return error_of(@"MTLLibraryErrorDomain", code, text); }
