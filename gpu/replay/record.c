/* Writes down what a program lets the GPU do, one job at a time, so that replay.c can do it again: under Debian, with another
 * version of the driver, as often as wanted. See format.h for the file and record.h for how it gets between the two.
 *
 * It records if the folder below exists and has a file "on" with the number of megabytes that a program may write. Before a job it
 * waits until the memory that the job can reach is quiet, and copies it; after the job it does so again. That is slow, so a job that is like
 * one before (the same shaders, sizes, formats and states) runs without being recorded. Recordings have the shaders and pictures of the
 * programs in them: they stay in build/. */
#define RECORDER
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <unistd.h>
#include "format.h"
#ifdef __APPLE__
#include "malum_drm_internal.h"
#include "rk3588_mali_uapi.h"
#define REC_MAP_OPTIONS (kIOMapAnywhere | 0x300u) /* kIOMapCopybackCache */
#define FOLDER "/private/var/tmp/astro-record"
#else
#include "malum_calls.h"
#include "panfrost_bo.h"
#include "rk3588_mali_uapi.h"
#define FOLDER "/tmp/astro-record"
#endif

enum { MAX_MEMORY = 512, MAX_RANGES = 16, UNIT_LIMIT = 128 << 20 };

/* ---- memory by its handle ---- */
#ifdef __APPLE__
static uint8_t *memory_open(uint32_t handle, uint64_t *size) {
    mach_vm_address_t at = 0;
    mach_vm_size_t bytes = 0;
    if (!g_malum_drm_conn || malum_bo_map(g_malum_drm_conn, handle, REC_MAP_OPTIONS, &at, &bytes)) return NULL;
    *size = bytes;
    return (uint8_t *)(uintptr_t)at;
}
static void memory_close(uint32_t handle) { (void)malum_bo_unmap(g_malum_drm_conn, handle, 1); }
#else
static uint8_t *memory_open(uint32_t handle, uint64_t *size) { return bo_memory(handle, size); }
static void memory_close(uint32_t handle) { (void)handle; }
#endif

/* ---- the file ---- */
static pthread_mutex_t g_lock;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static int g_file = -1;
static bool g_on, g_ready;
static uint64_t g_written, g_limit;
static uint32_t g_units, g_like, g_skipped;

struct set { struct rec_id *ids; size_t count, room; };
static bool set_add(struct set *s, struct rec_id id) { /* false: it is there already */
    if (s->count * 2 >= s->room) {
        const size_t room = s->room ? s->room * 2 : 4096;
        struct rec_id *ids = calloc(room, sizeof(*ids));
        if (!ids) return true;
        for (size_t i = 0; i < s->room; i++) {
            if (rec_none(s->ids[i])) continue;
            size_t k = s->ids[i].a & (room - 1);
            while (!rec_none(ids[k])) k = (k + 1) & (room - 1);
            ids[k] = s->ids[i];
        }
        free(s->ids), s->ids = ids, s->room = room;
    }
    size_t k = id.a & (s->room - 1);
    for (; !rec_none(s->ids[k]); k = (k + 1) & (s->room - 1))
        if (rec_same(s->ids[k], id)) return false;
    s->ids[k] = id, s->count++;
    return true;
}
static struct set g_blobs, g_written_pipes, g_kinds;

static void start(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a), pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE), pthread_mutex_init(&g_lock, &a);
    struct stat st;
    g_ready = !stat(FOLDER, &st) && S_ISDIR(st.st_mode);
}
static const char *program(void) {
#ifdef __APPLE__
    return getprogname();
#else
    return program_invocation_short_name;
#endif
}
static bool write_all(const void *data, size_t size) {
    for (const uint8_t *p = data; size;) {
        const ssize_t n = write(g_file, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(g_file), g_file = -1, g_on = false, g_ready = false; return false; }
        p += n, size -= (size_t)n, g_written += (uint64_t)n;
    }
    return true;
}
static void write_record(uint32_t tag, struct rec_out *o) {
    const struct rec_header h = {tag, 0, o->size};
    if (g_file >= 0 && !o->failed && write_all(&h, sizeof(h))) write_all(o->data, o->size);
}
/* Under the lock. Looks every half second whether somebody wants a recording */
static bool recording(void) {
    static uint64_t next;
    struct timespec t;
    if (!g_ready) return false;
    clock_gettime(CLOCK_MONOTONIC, &t);
    const uint64_t ms = (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
    if (ms >= next) {
        next = ms + 500, g_on = false;
        char text[32] = "";
        const int f = open(FOLDER "/on", O_RDONLY | O_CLOEXEC);
        if (f >= 0) {
            if (read(f, text, sizeof(text) - 1) > 0) g_limit = strtoull(text, NULL, 10) << 20, g_on = g_limit != 0;
            close(f);
        }
        if (g_on && g_file < 0) {
            char path[512];
            snprintf(path, sizeof(path), FOLDER "/%s.%d.rec", program(), (int)getpid());
            if ((g_file = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600)) < 0) return g_ready = g_on = false;
            struct rec_out o = {0};
            const struct rec_sizes s = rec_sizes();
            put(&o, &s, sizeof(s)), put_text(&o, program()), write_record(REC_HEAD, &o), free(o.data);
        }
    }
    return g_on && g_file >= 0 && g_written < g_limit;
}
static struct rec_id write_blob(const void *data, uint64_t size) {
    const struct rec_id id = rec_hash(data, size);
    if (!set_add(&g_blobs, id)) return id;
    struct rec_out o = {0};
    put(&o, &id, sizeof(id)), put_u64(&o, size), put_sparse(&o, data, size);
    write_record(REC_BLOB, &o), free(o.data);
    return id;
}

/* ---- pipelines: how each was made is kept, and written with the first job that uses it ---- */
struct piece { struct rec_id id; void *data; size_t size; };
struct pipe { struct pipe *next; const void *real; struct rec_id id; struct rec_out how; struct piece piece[2 + 2 * 32]; unsigned pieces; };
static struct pipe *g_pipes[1024];
static struct pipe **slot(const void *real) { return &g_pipes[((uintptr_t)real >> 4) & 1023]; }
static struct pipe *pipe_of(const void *real) {
    struct pipe *p = *slot(real);
    while (p && p->real != real) p = p->next;
    return p;
}
static void add_code(struct pipe *p, const void *data, size_t size) {
    struct piece c = {.size = size, .data = malloc(size ? size : 1)};
    if (!c.data || p->pieces == sizeof(p->piece) / sizeof(p->piece[0])) { free(c.data), p->how.failed = 1; return; }
    if (size) memcpy(c.data, data, size), c.id = rec_hash(data, size);
    p->piece[p->pieces++] = c;
    put(&p->how, &c.id, sizeof(c.id));
}
static void add_linked(struct pipe *p, const struct mfrp_linked_function *f, unsigned n) {
    put_u32(&p->how, f ? n : 0);
    for (unsigned i = 0; f && i < n; i++) put_text(&p->how, f[i].name), add_code(p, f[i].bitcode, f[i].size);
}
static void add_struct(struct pipe *p, const void *data, size_t size) { put_u32(&p->how, data != NULL); if (data) put_sparse(&p->how, data, size); }
static void drop_pipe(struct pipe *p) {
    for (unsigned i = 0; i < p->pieces; i++) free(p->piece[i].data);
    free(p->how.data), free(p);
}
static void forget(const void *real) {
    pthread_mutex_lock(&g_lock);
    for (struct pipe **at = slot(real); *at; at = &(*at)->next)
        if ((*at)->real == real) { struct pipe *p = *at; *at = p->next, drop_pipe(p); break; }
    pthread_mutex_unlock(&g_lock);
}
static struct pipe *new_pipe(bool render) {
    pthread_once(&g_once, start);
    struct pipe *p = g_ready ? calloc(1, sizeof(*p)) : NULL;
    if (p) put_u32(&p->how, render);
    return p;
}
static void keep(struct pipe *p, const void *real) {
    if (!p) return;
    if (!real || p->how.failed) { drop_pipe(p); return; }
    p->real = real, p->id = rec_hash(p->how.data, p->how.size);
    pthread_mutex_lock(&g_lock);
    for (struct pipe **at = slot(real); *at; at = &(*at)->next)
        if ((*at)->real == real) { struct pipe *old = *at; *at = old->next, drop_pipe(old); break; } /* a render pipeline can be shared */
    p->next = *slot(real), *slot(real) = p;
    pthread_mutex_unlock(&g_lock);
}
static void write_pipe(struct pipe *p) {
    if (!set_add(&g_written_pipes, p->id)) return;
    for (unsigned i = 0; i < p->pieces; i++) if (p->piece[i].size) write_blob(p->piece[i].data, p->piece[i].size);
    struct rec_out o = {0};
    put(&o, &p->id, sizeof(p->id)), put(&o, p->how.data, p->how.size), write_record(REC_PIPE, &o), free(o.data);
}

static struct pipe *kernel(const void *code, size_t size, const char *name, const struct mf_air_constants *c, const struct mfrp_linked_function *l, unsigned n,
                           const struct mf_air_stage_input *in) {
    struct pipe *p = new_pipe(false);
    if (p) put_text(&p->how, name), add_code(p, code, size), add_struct(p, c, sizeof(*c)), add_linked(p, l, n), add_struct(p, in, sizeof(*in));
    return p;
}
struct mfcs_pipeline *rec_pipeline_create(const void *code, size_t size, const char *name, const struct mf_air_constants *c, char *err, size_t n) {
    struct mfcs_pipeline *real = mfcs_pipeline_create(code, size, name, c, err, n);
    return keep(kernel(code, size, name, c, NULL, 0, NULL), real), real;
}
struct mfcs_pipeline *rec_pipeline_create_raw(const void *code, size_t size, const char *name, const uint64_t set[2], const uint8_t bytes[128][16], char *err, size_t n) {
    struct mfcs_pipeline *real = mfcs_pipeline_create_raw(code, size, name, set, bytes, err, n);
    struct mf_air_constants c;
    _Static_assert(sizeof(c) == sizeof(struct mfcs_constants), "the two kinds of constants are laid out alike");
    memset(&c, 0, sizeof(c));
    if (set && bytes) memcpy(c.set, set, sizeof(c.set)), memcpy(c.value, bytes, sizeof(c.value));
    return keep(kernel(code, size, name, set && bytes ? &c : NULL, NULL, 0, NULL), real), real;
}
struct mfcs_pipeline *rec_pipeline_create_linked(const void *code, size_t size, const char *name, const struct mf_air_constants *c, const struct mfrp_linked_function *l,
                                                 unsigned count, char *err, size_t n) {
    struct mfcs_pipeline *real = mfcs_pipeline_create_linked(code, size, name, c, l, count, err, n);
    return keep(kernel(code, size, name, c, l, count, NULL), real), real;
}
struct mfcs_pipeline *rec_pipeline_create_with_input(const void *code, size_t size, const char *name, const struct mf_air_constants *c, const struct mfrp_linked_function *l,
                                                     unsigned count, const struct mf_air_stage_input *in, char *err, size_t n) {
    struct mfcs_pipeline *real = mfcs_pipeline_create_with_input(code, size, name, c, l, count, in, err, n);
    return keep(kernel(code, size, name, c, l, count, in), real), real;
}
void rec_pipeline_destroy(struct mfcs_pipeline *p) { forget(p), mfcs_pipeline_destroy(p); }

struct mfrp_pipeline *rec_render_create(const struct mfrp_pipeline_desc *d, char *err, size_t n) {
    struct pipe *p = d ? new_pipe(true) : NULL;
    if (p) {
        struct mfrp_pipeline_desc plain;
        memcpy(&plain, d, sizeof(plain));
        plain.vs_bitcode = plain.fs_bitcode = NULL, plain.vs_name = plain.fs_name = NULL, plain.vs_linked = plain.fs_linked = NULL, plain.vs_constants = plain.fs_constants = NULL;
        plain.vs_size = plain.fs_size = 0, plain.vs_linked_count = plain.fs_linked_count = 0, plain.defer_translation = 0;
        add_struct(p, &plain, sizeof(plain));
        put_text(&p->how, d->vs_name), add_code(p, d->vs_bitcode, d->vs_bitcode ? d->vs_size : 0), put_text(&p->how, d->fs_name), add_code(p, d->fs_bitcode, d->fs_bitcode ? d->fs_size : 0);
        add_linked(p, d->vs_linked, d->vs_linked_count), add_linked(p, d->fs_linked, d->fs_linked_count);
        add_struct(p, d->vs_constants, sizeof(*d->vs_constants)), add_struct(p, d->fs_constants, sizeof(*d->fs_constants));
    }
    struct mfrp_pipeline *real = mfrp_pipeline_create(d, err, n);
    return keep(p, real), real;
}
void rec_render_destroy(struct mfrp_pipeline *p) { forget(p), mfrp_pipeline_destroy(p); }

/* ---- the memory of one job ---- */
struct range { uint64_t from, to; struct rec_id before; };
struct memory { uint32_t handle, key; struct range range[MAX_RANGES]; unsigned ranges; uint64_t size; };
struct unit { struct memory memory[MAX_MEMORY]; unsigned memories; struct rec_out body; struct rec_id like; bool skip; };

static void like(struct unit *u, const void *data, size_t size) {
    const struct rec_id h = rec_hash(data, size);
    u->like.a = (u->like.a ^ h.a) * 0x9fb21c651e98df25ull + 1, u->like.b = (u->like.b + h.b) * 0xff51afd7ed558ccdull ^ u->like.a >> 31;
}
static void like_u32(struct unit *u, uint32_t v) { like(u, &v, 4); }

/* Handles are changed to 1 + the memory's place in the unit. Two handles of one IOSurface are one memory */
static uint32_t reach(struct unit *u, uint32_t handle, uint32_t alias, uint64_t from, uint64_t to) {
    if (!handle) return 0;
    const uint32_t key = alias ? alias | 1u << 31 : handle;
    unsigned i = 0;
    while (i < u->memories && u->memory[i].key != key) i++;
    if (i == MAX_MEMORY) { u->skip = true; return 0; }
    struct memory *m = &u->memory[i];
    if (i == u->memories) {
        *m = (struct memory){.handle = handle, .key = key}, u->memories++;
        if (!memory_open(handle, &m->size)) u->skip = true;
        else memory_close(handle);
    }
    if (to > m->size) to = m->size;
    if (from >= to) return i + 1;
    for (unsigned k = 0; k < m->ranges;) { /* joined with what it touches */
        struct range *r = &m->range[k];
        if (from > r->to || to < r->from) { k++; continue; }
        if (r->from < from) from = r->from;
        if (r->to > to) to = r->to;
        *r = m->range[--m->ranges], k = 0;
    }
    if (m->ranges == MAX_RANGES) { /* one that has it all, then */
        for (unsigned k = 0; k < m->ranges; k++) { if (m->range[k].from < from) from = m->range[k].from; if (m->range[k].to > to) to = m->range[k].to; }
        m->ranges = 0;
    }
    m->range[m->ranges++] = (struct range){.from = from, .to = to};
    return i + 1;
}
static bool depth_with_stencil(uint32_t format) { return format == 253 || format == 255 || format == 260 || format == 261 || format == 262; }

static void add_buffer(struct unit *u, struct mfcs_buffer *b) {
    b->contents = NULL, b->va = 0;
    if (b->bytes) { b->handle = 0; return; }
    b->handle = reach(u, b->handle, b->alias, b->offset, b->size ? (uint64_t)b->offset + b->size : UINT64_MAX);
    b->alias = b->surface_id = 0;
}
static void add_texture(struct unit *u, struct mfcs_texture *t) {
    if (!t->handle) { memset(t, 0, sizeof(*t)); return; }
    const uint64_t rows = (uint64_t)t->height * (t->layers ? t->layers : 1);
    uint64_t from = t->offset, to = t->offset + rows * t->pitch;
    for (uint32_t l = 1; l < t->levels && l < MFCS_MAX_LEVELS; l++) {
        const uint64_t h = t->height >> l ? t->height >> l : 1, end = t->level_offset[l] + h * (t->layers ? t->layers : 1) * t->level_pitch[l];
        if (t->level_offset[l] < from) from = t->level_offset[l];
        if (end > to) to = end;
    }
    if (depth_with_stencil(t->pixel_format) || t->kind == MFCS_TEX_2D_MS) to = UINT64_MAX; /* the stencil lies behind the depth, and the samples behind each other */
    const uint32_t shape[] = {t->width, t->height, t->pixel_format, t->kind, t->layers, t->levels, t->swizzle};
    like(u, shape, sizeof(shape));
    t->handle = reach(u, t->handle, t->alias, from, to);
    t->va = t->alias = t->surface_id = 0, t->gen = 0;
}
static void add_attachment(struct unit *u, struct mfrp_attachment *a, uint32_t layers, uint32_t samples) {
    const uint32_t shape[] = {a->pixel_format, a->width, a->height, a->load, a->store, a->resolve};
    like(u, shape, sizeof(shape));
    const uint64_t rows = (uint64_t)a->height * (layers > 1 && !a->layer_stride ? layers : 1), stride = (uint64_t)a->layer_stride * (layers > 1 ? layers - 1 : 0);
    const bool all = depth_with_stencil(a->pixel_format) || samples > 1;
    a->handle = reach(u, a->handle, a->alias, a->offset, all ? UINT64_MAX : a->offset + stride + rows * a->pitch);
    a->resolve_handle = reach(u, a->resolve_handle, a->resolve_alias, a->resolve_offset, a->resolve_offset + stride + (uint64_t)a->height * a->resolve_pitch);
    a->va = a->resolve_va = a->alias = a->resolve_alias = 0;
}
static void put_bytes(struct unit *u, struct mfcs_buffer *b) { /* what was given with setBytes */
    for (unsigned i = 0; i < MFCS_MAX_BUFFERS; i++, b++)
        if (b->bytes) put(&u->body, b->bytes, b->bytes_len), b->bytes = (const void *)(uintptr_t)1;
        else b->bytes_len = 0;
}

static void wait_all(struct unit *u) { for (unsigned i = 0; i < u->memories; i++) mfrp_wait_resource(u->memory[i].handle); }
static const uint8_t *look(struct memory *m) {
    uint64_t size;
    const uint8_t *p = memory_open(m->handle, &size);
    if (p) (void)malum_drm_bo_sync(m->handle, 0, 0, MALUM_MALI_SYNC_CLEAN_INV);
    return p;
}
static bool before(struct unit *u) {
    if (u->skip || u->body.failed) { g_skipped++; return false; }
    if (!set_add(&g_kinds, u->like)) { g_like++; return false; }
    uint64_t total = 0;
    for (unsigned i = 0; i < u->memories; i++) for (unsigned k = 0; k < u->memory[i].ranges; k++) total += u->memory[i].range[k].to - u->memory[i].range[k].from;
    if (total > UNIT_LIMIT) { g_skipped++; return false; }
    wait_all(u);
    for (unsigned i = 0; i < u->memories; i++) {
        struct memory *m = &u->memory[i];
        const uint8_t *p = look(m);
        if (!p) { g_skipped++; return false; }
        for (unsigned k = 0; k < m->ranges; k++) m->range[k].before = write_blob(p + m->range[k].from, m->range[k].to - m->range[k].from);
        memory_close(m->handle);
    }
    return true;
}
static void after(struct unit *u, bool pass, bool ok, const uint64_t *counts, uint32_t n) {
    wait_all(u);
    struct rec_out o = {0};
    put_u32(&o, g_units++), put_u32(&o, pass), put(&o, &u->like, sizeof(u->like)), put_u32(&o, ok), put_u32(&o, u->memories);
    for (unsigned i = 0; i < u->memories; i++) {
        struct memory *m = &u->memory[i];
        const uint8_t *p = look(m);
        put_u64(&o, m->size), put_u32(&o, m->ranges);
        for (unsigned k = 0; k < m->ranges; k++) {
            struct range *r = &m->range[k];
            const struct rec_id now = p ? write_blob(p + r->from, r->to - r->from) : r->before;
            put_u64(&o, r->from), put_u64(&o, r->to), put(&o, &r->before, sizeof(r->before)), put(&o, &now, sizeof(now));
        }
        if (p) memory_close(m->handle);
    }
    put_u32(&o, counts ? n : 0), put(&o, counts, counts ? n * sizeof(*counts) : 0);
    put(&o, u->body.data, u->body.size);
    write_record(REC_UNIT, &o), free(o.data);
}

/* ---- dispatches ---- */
int rec_dispatch(struct mfcs_pipeline *real, struct mfcs_bindings *bind, const uint32_t groups[3], const uint32_t threads[3], const uint32_t *grid, char *err, size_t n) {
    pthread_once(&g_once, start);
    if (!g_ready || !real || !bind) return mfcs_dispatch(real, bind, groups, threads, grid, err, n);
    pthread_mutex_lock(&g_lock);
    struct pipe *p = recording() ? pipe_of(real) : NULL;
    struct unit *u = p ? calloc(1, sizeof(*u)) : NULL;
    struct mfcs_bindings *b = u ? malloc(sizeof(*b)) : NULL;
    bool write = false;
    if (b) {
        memcpy(b, bind, sizeof(*b)), b->ticket = NULL, b->queue_behind = b->queued = 0;
        like(u, &p->id, sizeof(p->id)), like(u, groups, 12), like(u, threads, 12);
        if (grid) like(u, grid, 12);
        put(&u->body, &p->id, sizeof(p->id)), put(&u->body, groups, 12), put(&u->body, threads, 12), put_u32(&u->body, grid != NULL);
        if (grid) put(&u->body, grid, 12);
        for (unsigned i = 0; i < MFCS_MAX_BUFFERS; i++) add_buffer(u, &b->buffers[i]);
        for (unsigned i = 0; i < MFCS_MAX_TEXTURES; i++) add_texture(u, &b->textures[i]);
        struct rec_out *o = &u->body;
        struct mfcs_bindings plain;
        memcpy(&plain, b, sizeof(plain));
        for (unsigned i = 0; i < MFCS_MAX_BUFFERS; i++) if (plain.buffers[i].bytes) plain.buffers[i].bytes = (const void *)(uintptr_t)1; else plain.buffers[i].bytes_len = 0;
        put_sparse(o, &plain, sizeof(plain)), put_bytes(u, b->buffers);
        if ((write = before(u))) write_pipe(p);
    }
    const int ok = mfcs_dispatch(real, bind, groups, threads, grid, err, n);
    if (write) after(u, false, ok, NULL, 0);
    if (u) free(u->body.data);
    free(b), free(u);
    pthread_mutex_unlock(&g_lock);
    return ok;
}

/* ---- passes: recorded while they are drawn, and written when they end ---- */
struct pass { struct pass *next; const void *real; struct unit u; struct rec_id pipes[256]; unsigned pipe_count; uint64_t *counts; uint32_t n; };
static struct pass *g_passes;
static struct pass *pass_of(const void *real) {
    struct pass *p = g_passes;
    while (p && p->real != real) p = p->next;
    return p;
}
struct mfrp_pass *rec_pass_begin(const struct mfrp_pass_desc *d, char *err, size_t n) {
    pthread_once(&g_once, start);
    struct mfrp_pass *real = mfrp_pass_begin(d, err, n);
    if (!g_ready || !real) return real;
    pthread_mutex_lock(&g_lock);
    struct pass *p = recording() ? calloc(1, sizeof(*p)) : NULL;
    if (p) {
        struct mfrp_pass_desc plain;
        memcpy(&plain, d, sizeof(plain));
        for (unsigned i = 0; i < MFRP_MAX_RTS; i++) add_attachment(&p->u, &plain.color[i], d->layers, d->samples);
        add_attachment(&p->u, &plain.depth, d->layers, d->samples), add_attachment(&p->u, &plain.stencil, d->layers, d->samples);
        like_u32(&p->u, d->width), like_u32(&p->u, d->height), like_u32(&p->u, d->samples), like_u32(&p->u, d->layers);
        put_sparse(&p->u.body, &plain, sizeof(plain));
        p->real = real, p->next = g_passes, g_passes = p;
    }
    pthread_mutex_unlock(&g_lock);
    return real;
}
static struct pass *step(const void *real, uint32_t what, uint32_t a, uint32_t b, uint32_t c) { /* with the lock, or NULL without it */
    if (!g_ready) return NULL;
    pthread_mutex_lock(&g_lock);
    struct pass *p = pass_of(real);
    if (!p) { pthread_mutex_unlock(&g_lock); return NULL; }
    put_u32(&p->u.body, what), put_u32(&p->u.body, a), put_u32(&p->u.body, b), put_u32(&p->u.body, c);
    if (what != STEP_COUNT) like_u32(&p->u, what), like_u32(&p->u, a), like_u32(&p->u, b), like_u32(&p->u, c);
    return p;
}
static void done(struct pass *p) { if (p) pthread_mutex_unlock(&g_lock); }

int rec_draw(struct mfrp_pass *real, const struct mfrp_draw_state *st, const struct mfrp_draw *dr, char *err, size_t n) {
    struct pass *p = st && dr ? step(real, STEP_DRAW, 0, 0, 0) : NULL;
    if (p) {
        struct pipe *pipe = pipe_of(st->pipeline);
        struct mfrp_draw_state *s = malloc(sizeof(*s));
        struct unit *u = &p->u;
        if (!pipe || !s) u->skip = true;
        else {
            unsigned i = 0;
            while (i < p->pipe_count && !rec_same(p->pipes[i], pipe->id)) i++;
            if (i == p->pipe_count) { if (i < 256) p->pipes[p->pipe_count++] = pipe->id, write_pipe(pipe); else u->skip = true; }
            memcpy(s, st, sizeof(*s));
            s->pipeline = NULL, s->config = NULL, s->config_size = 0, s->fs_values = 0, s->vs.tex_gen = s->fs.tex_gen = 0;
            struct mfrp_draw d = *dr;
            like(u, &pipe->id, sizeof(pipe->id)), like_u32(u, d.primitive), like_u32(u, d.vertex_count), like_u32(u, d.instance_count), like_u32(u, d.indexed);
            const uint32_t state[] = {s->cull_mode, s->winding, s->depth_compare, s->depth_write, s->stencil_enabled, s->has_blend_color, s->depth_clamp, s->fill_lines, s->has_scissor, s->depth_bounds};
            like(u, state, sizeof(state));
            struct mfrp_stage_bindings *stage[2] = {&s->vs, &s->fs};
            for (unsigned k = 0; k < 2; k++) {
                for (i = 0; i < MFCS_MAX_BUFFERS; i++) { add_buffer(u, &stage[k]->buffers[i]); if (!stage[k]->buffers[i].bytes) stage[k]->buffers[i].bytes_len = 0; }
                for (i = 0; i < MFCS_MAX_TEXTURES; i++) add_texture(u, &stage[k]->textures[i]);
            }
            if (d.indexed) {
                const uint64_t each = d.index_type ? 4 : 2, from = d.index.offset + d.vertex_start * each;
                d.index.handle = reach(u, d.index.handle, d.index.alias, from, from + d.vertex_count * each), d.index.alias = d.index.surface_id = 0, d.index.contents = NULL;
            } else memset(&d.index, 0, sizeof(d.index));
            struct rec_out *o = &u->body;
            put(o, &pipe->id, sizeof(pipe->id)), put_sparse(o, &d, sizeof(d));
            const void *bytes[2][MFCS_MAX_BUFFERS];
            for (unsigned k = 0; k < 2; k++) for (i = 0; i < MFCS_MAX_BUFFERS; i++) { bytes[k][i] = stage[k]->buffers[i].bytes; if (bytes[k][i]) stage[k]->buffers[i].bytes = (const void *)(uintptr_t)1; }
            put_sparse(o, s, sizeof(*s));
            for (unsigned k = 0; k < 2; k++) for (i = 0; i < MFCS_MAX_BUFFERS; i++) if (bytes[k][i]) put(o, bytes[k][i], stage[k]->buffers[i].bytes_len);
            if (d.indexed && d.index.bytes) u->skip = true;
        }
        free(s);
    }
    done(p);
    return mfrp_draw(real, st, dr, err, n);
}
int rec_pass_count(struct mfrp_pass *real, uint32_t entry) { done(step(real, STEP_COUNT, entry, 0, 0)); return mfrp_pass_count(real, entry); }
int rec_pass_barrier(struct mfrp_pass *real, char *err, size_t n) { done(step(real, STEP_BARRIER, 0, 0, 0)); return mfrp_pass_barrier(real, err, n); }
int rec_pass_set_color_store(struct mfrp_pass *real, unsigned i, uint8_t store, uint8_t resolve, char *err, size_t n) {
    done(step(real, STEP_COLOR_STORE, i, store, resolve));
    return mfrp_pass_set_color_store(real, i, store, resolve, err, n);
}
int rec_pass_set_zs_store(struct mfrp_pass *real, uint8_t stencil, uint8_t store) { done(step(real, STEP_ZS_STORE, stencil, store, 0)); return mfrp_pass_set_zs_store(real, stencil, store); }
void rec_pass_set_depth_resolve(struct mfrp_pass *real, uint8_t resolve) { done(step(real, STEP_DEPTH_RESOLVE, resolve, 0, 0)); mfrp_pass_set_depth_resolve(real, resolve); }
void rec_pass_counts(struct mfrp_pass *real, uint64_t *counts, uint32_t n) {
    if (g_ready) {
        pthread_mutex_lock(&g_lock);
        struct pass *p = pass_of(real);
        if (p) p->counts = counts, p->n = n;
        pthread_mutex_unlock(&g_lock);
    }
    mfrp_pass_counts(real, counts, n);
}
static struct pass *take_pass(const void *real) { /* the lock stays */
    for (struct pass **at = &g_passes; *at; at = &(*at)->next)
        if ((*at)->real == real) { struct pass *p = *at; *at = p->next; return p; }
    return NULL;
}
int rec_pass_end_mip(struct mfrp_pass *real, const struct mfcs_texture *root, uint64_t gen, uint64_t *us, char *err, size_t n) {
    if (!g_ready) return mfrp_pass_end_mip(real, root, gen, us, err, n);
    pthread_mutex_lock(&g_lock);
    struct pass *p = take_pass(real);
    bool write = false;
    if (p) put_u32(&p->u.body, STEP_END), put_u32(&p->u.body, 0), put_u32(&p->u.body, 0), put_u32(&p->u.body, 0), write = before(&p->u);
    const int ok = mfrp_pass_end_mip(real, root, gen, us, err, n);
    if (write) after(&p->u, true, ok, p->counts, p->n);
    if (p) free(p->u.body.data), free(p);
    pthread_mutex_unlock(&g_lock);
    return ok;
}
int rec_pass_end(struct mfrp_pass *real, uint64_t *us, char *err, size_t n) { return rec_pass_end_mip(real, NULL, 0, us, err, n); }
void rec_pass_abort(struct mfrp_pass *real) {
    if (g_ready) {
        pthread_mutex_lock(&g_lock);
        struct pass *p = take_pass(real);
        if (p) free(p->u.body.data), free(p);
        pthread_mutex_unlock(&g_lock);
    }
    mfrp_pass_abort(real);
}
