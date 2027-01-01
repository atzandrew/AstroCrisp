/* SPDX-License-Identifier: MIT */
#include "mali_guard.h"
#include "mali_service.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include <pthread/qos.h>
#endif

#include "compiler/glsl_types.h"
#include "mali_cache.h"
#include "util/mesa-blake3.h"

enum { THREADS = 2, STACK = 8 << 20 /* LLVM and NIR go deep */, MOST_BYTES = 64 << 20 /* on disk, for a program */, TEXT = 512 };

/* ---- a thread's place among others. While somebody waits for it, a compile has the place of who waits ---- */
#ifdef __APPLE__
typedef qos_class_t urgency;
static urgency urgency_of_caller(void) { const qos_class_t q = qos_class_self(); return q == QOS_CLASS_UNSPECIFIED ? QOS_CLASS_DEFAULT : q; }
static void begin_low(void) { pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0); }
static void *raise_thread(pthread_t t, urgency q) { return pthread_override_qos_class_start_np(t, q, 0); }
static void lower_thread(void *raised) { pthread_override_qos_class_end_np(raised); }
#else
typedef int urgency;
static urgency urgency_of_caller(void) { return 1; }
static void begin_low(void) {}
static void *raise_thread(pthread_t t, urgency q) { (void)t, (void)q; return NULL; }
static void lower_thread(void *raised) { (void)raised; }
#endif

struct waiter { struct waiter *next; mali_service_done *done; void *user; };
struct job {
    struct job *next; /* of those that wait for a thread, or of those that run */
    uint8_t key[32];
    struct mali_request q; /* with what it points to behind it */
    struct waiter *waiters, **last;
    urgency urgency;  /* 0: nobody stands and waits */
    pthread_t thread; /* that runs it */
    void *raised;
};
struct mali_service {
    pthread_mutex_t lock;
    pthread_cond_t work;
    pthread_t thread[THREADS];
    unsigned threads, idle;
    bool end;
    struct job *first, *running; /* in the order they came, but those that somebody waits for come before the others */
    struct mali_cache *cache;
    uint8_t build[32];
    struct mali_service_counts counts;
};

void mali_binary_release(struct mali_binary *b) {
    if (!b || __atomic_sub_fetch(&b->references, 1, __ATOMIC_ACQ_REL)) return;
    for (unsigned i = 0; i < 2; i++) util_dynarray_fini(&b->function[i].code);
    free(b);
}

/* ---- requests: a key, and a copy ---- */

/* Each part with its length, so that no two requests give the same bytes */
static void part(struct mesa_blake3 *h, const void *data, uint64_t size) { _mesa_blake3_update(h, &size, 8), _mesa_blake3_update(h, data, size); }
static void source_part(struct mesa_blake3 *h, const struct mali_source *s) {
    part(h, s->air, s->air ? s->size : 0), part(h, s->name, s->air ? strlen(s->name) : 0), part(h, s->constants, s->air && s->constants ? sizeof(*s->constants) : 0);
}
static void key_of(const uint8_t build[32], const struct mali_request *q, uint8_t to[32]) {
    struct mesa_blake3 h;
    _mesa_blake3_init(&h);
    part(&h, build, 32);
    const struct mali_source *const all[3] = {&q->vertex, &q->fragment, &q->kernel};
    for (unsigned i = 0; i < 3; i++) {
        source_part(&h, all[i]), part(&h, &q->linked_count[i], sizeof(unsigned));
        for (unsigned k = 0; k < q->linked_count[i]; k++) source_part(&h, &q->linked[i][k]);
    }
    /* As bytes. What lies between the members is zero in a request from calloc or {0}; if not, that only means another compile */
    part(&h, &q->fixed, sizeof(q->fixed)), part(&h, &q->vertex_buffers, 4), part(&h, &q->stage_input.stage_input, sizeof(q->stage_input.stage_input));
    part(&h, &q->max_threads, 2), part(&h, q->required, 6);
    _mesa_blake3_final(&h, to);
}

/* One walk measures ('to' NULL), the next one copies */
struct copy { uint8_t *to; size_t used; };
static const void *copied(struct copy *c, const void *data, size_t size) {
    void *const at = c->to ? c->to + c->used : NULL;
    if (at) memcpy(at, data, size);
    c->used += (size + 15) & ~(size_t)15;
    return at;
}
static void copy_source(struct copy *c, const struct mali_source *s, struct mali_source *to) {
    *to = (struct mali_source){.size = s->size};
    if (!s->air) return;
    to->air = copied(c, s->air, s->size), to->name = copied(c, s->name, strlen(s->name) + 1);
    if (s->constants) to->constants = copied(c, s->constants, sizeof(*s->constants));
}
static void copy_request(struct copy *c, const struct mali_request *q, struct mali_request *to) {
    *to = *q;
    copy_source(c, &q->vertex, &to->vertex), copy_source(c, &q->fragment, &to->fragment), copy_source(c, &q->kernel, &to->kernel);
    struct mali_source *const all[3] = {&to->vertex, &to->fragment, &to->kernel};
    for (unsigned i = 0; i < 3; i++) {
        if (!q->linked_count[i]) { to->linked[i] = NULL; continue; }
        struct mali_source *const list = (void *)copied(c, q->linked[i], q->linked_count[i] * sizeof(**q->linked));
        for (unsigned k = 0; k < q->linked_count[i]; k++) copy_source(c, &q->linked[i][k], list ? &list[k] : &(struct mali_source){0});
        to->linked[i] = all[i]->linked = list, all[i]->linked_count = q->linked_count[i];
    }
}

/* ---- the threads ---- */

static bool compile(const struct mali_request *q, struct mali_binary *b, char *err) {
    for (unsigned i = 0; i < 2; i++) util_dynarray_init(&b->function[i].code, NULL);
    if (q->kernel.air) {
        const struct mf_air_stage_input *const in = &q->stage_input.stage_input;
        static const struct mf_air_stage_input none;
        return mali_compile_kernel(&q->kernel, memcmp(in, &none, sizeof(none)) ? in : NULL, q->max_threads, q->required[0] ? q->required : NULL, b->function, &b->functions,
                                   &b->max_threads, &b->plain_threads, err, TEXT);
    }
    b->functions = 2;
    return mali_compile_pair(&q->vertex, q->fragment.air ? &q->fragment : NULL, &q->fixed, q->vertex_buffers, &b->function[0], &b->function[1], err, TEXT);
}
struct compiling { const struct mali_request *q; struct mali_binary *b; char *err; bool good; };
static void compile_guarded(void *context) {
    struct compiling *const c = context;
    c->good = compile(c->q, c->b, c->err);
}
static struct mali_binary *run(struct mali_service *s, const struct job *j, char *err, bool *read) {
    struct mali_binary *b = calloc(1, sizeof(*b));
    if (!b) return snprintf(err, TEXT, "no memory"), NULL;
    *read = s->cache && mali_cache_read(s->cache, j->key, b);
    b->references = 1;
    if (*read) return b;
    struct compiling c = {&j->q, b, err, false};
    if (!mali_guarded(compile_guarded, &c, err, TEXT)) return NULL; /* and 'b' is lost */
    if (!c.good) {
        if (!err[0]) snprintf(err, TEXT, "the compiler gave no reason");
        return mali_binary_release(b), NULL;
    }
    if (s->cache) mali_cache_write(s->cache, j->key, b);
    return b;
}

static void *thread(void *service) {
    struct mali_service *const s = service;
    begin_low();
    pthread_mutex_lock(&s->lock);
    while (true) {
        struct job *const j = s->first;
        if (!j) {
            if (s->end) break;
            if (mali_cache_due(s->cache)) { /* nobody waits for anything */
                pthread_mutex_unlock(&s->lock), mali_cache_trim(s->cache), pthread_mutex_lock(&s->lock);
                continue;
            }
            s->idle++, pthread_cond_wait(&s->work, &s->lock), s->idle--;
            continue;
        }
        s->first = j->next;
        j->next = s->running, s->running = j, j->thread = pthread_self();
        if (j->urgency) j->raised = raise_thread(j->thread, j->urgency);
        pthread_mutex_unlock(&s->lock);

        char err[TEXT] = "";
        bool read;
        struct mali_binary *const b = run(s, j, err, &read);

        pthread_mutex_lock(&s->lock);
        for (struct job **p = &s->running; *p; p = &(*p)->next) if (*p == j) { *p = j->next; break; } /* from here on nobody joins it */
        if (b && read) s->counts.from_disk++;
        else if (b) s->counts.compiled++;
        else s->counts.refused++;
        pthread_mutex_unlock(&s->lock);
        for (struct waiter *w = j->waiters, *next; w; w = next) {
            next = w->next;
            if (b) __atomic_add_fetch(&b->references, 1, __ATOMIC_RELAXED);
            w->done(w->user, b, b ? NULL : err), free(w);
        }
        mali_binary_release(b);
        if (j->raised) lower_thread(j->raised);
        free(j);
        pthread_mutex_lock(&s->lock);
    }
    pthread_mutex_unlock(&s->lock);
    return NULL;
}
static bool more_threads(struct mali_service *s) { /* with the lock. True: there is one */
    unsigned queued = 0; /* an idle thread that was woken for one job still counts as idle */
    for (const struct job *j = s->first; j; j = j->next) queued++;
    if (queued <= s->idle || s->threads == THREADS) return true;
    pthread_attr_t a;
    if (pthread_attr_init(&a)) return s->threads;
    if (!pthread_attr_setstacksize(&a, STACK) && !pthread_create(&s->thread[s->threads], &a, thread, s)) s->threads++;
    pthread_attr_destroy(&a);
    return s->threads;
}

/* Puts it behind the last one that is at least as urgent */
static void queue(struct mali_service *s, struct job *j) {
    struct job **p = &s->first;
    while (*p && (*p)->urgency >= j->urgency) p = &(*p)->next;
    j->next = *p, *p = j;
}
static void start(struct mali_service *s, const struct mali_request *q, urgency urgent, mali_service_done *done, void *user) {
    uint8_t key[32];
    key_of(s->build, q, key);
    struct copy size = {0};
    struct mali_request measured;
    copy_request(&size, q, &measured);
    struct waiter *const w = malloc(sizeof(*w));
    struct job *const mine = calloc(1, ALIGN_POT(sizeof(*mine), 16) + size.used), *j = NULL;
    if (!w || !mine) return free(w), free(mine), done(user, NULL, "no memory");
    *w = (struct waiter){NULL, done, user};
    memcpy(mine->key, key, 32), mine->last = &mine->waiters;
    copy_request(&(struct copy){(uint8_t *)mine + ALIGN_POT(sizeof(*mine), 16), 0}, q, &mine->q);

    pthread_mutex_lock(&s->lock);
    s->counts.asked++;
    bool running = true;
    for (j = s->running; j && memcmp(j->key, key, 32);) j = j->next;
    struct job **before = &s->first;
    if (!j) for (running = false; (j = *before) && memcmp(j->key, key, 32);) before = &j->next;
    if (j) s->counts.joined++;
    const bool joined = j;
    if (!j) {
        mine->urgency = urgent, j = mine;
        queue(s, j);
    } else if (urgent > j->urgency) {
        j->urgency = urgent;
        if (running) { /* the new place first, so that it never falls back in between */
            void *const old = j->raised;
            j->raised = raise_thread(j->thread, urgent);
            if (old) lower_thread(old);
        } else {
            *before = j->next;
            queue(s, j);
        }
    }
    *j->last = w, j->last = &w->next;
    const bool lives = joined || more_threads(s);
    if (!lives) { /* the system gives no thread: then there is no other job either */
        s->first = NULL;
        pthread_mutex_unlock(&s->lock);
        return free(w), free(mine), done(user, NULL, "no thread for the compiler");
    }
    pthread_cond_signal(&s->work);
    pthread_mutex_unlock(&s->lock);
    if (joined) free(mine);
}
void mali_service_start(struct mali_service *s, const struct mali_request *q, mali_service_done *done, void *user) { start(s, q, 0, done, user); }

struct waiting { pthread_mutex_t lock; pthread_cond_t done; bool is; struct mali_binary *result; char *error; size_t size; };
static void waited(void *user, struct mali_binary *b, const char *error) {
    struct waiting *const w = user;
    pthread_mutex_lock(&w->lock);
    w->result = b, w->is = true;
    if (!b && w->size) snprintf(w->error, w->size, "%s", error);
    pthread_cond_signal(&w->done);
    pthread_mutex_unlock(&w->lock);
}
struct mali_binary *mali_service_wait(struct mali_service *s, const struct mali_request *q, char *error, size_t size) {
    struct waiting w = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, .error = error, .size = size};
    start(s, q, urgency_of_caller(), waited, &w);
    pthread_mutex_lock(&w.lock);
    while (!w.is) pthread_cond_wait(&w.done, &w.lock);
    pthread_mutex_unlock(&w.lock);
    pthread_cond_destroy(&w.done), pthread_mutex_destroy(&w.lock);
    return w.result;
}

void mali_service_counted(struct mali_service *s, struct mali_service_counts *to) {
    pthread_mutex_lock(&s->lock), *to = s->counts, pthread_mutex_unlock(&s->lock);
}
struct mali_service *mali_service_make(const char *folder, const uint8_t build[32]) {
    struct mali_service *const s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    pthread_mutex_init(&s->lock, NULL), pthread_cond_init(&s->work, NULL);
    memcpy(s->build, build, 32);
    s->cache = mali_cache_open(folder, MOST_BYTES);
    glsl_type_singleton_init_or_ref(); /* NIR's types, for all threads */
    return s;
}
void mali_service_free(struct mali_service *s) {
    if (!s) return;
    pthread_mutex_lock(&s->lock), s->end = true, pthread_cond_broadcast(&s->work);
    const unsigned threads = s->threads;
    pthread_mutex_unlock(&s->lock);
    for (unsigned i = 0; i < threads; i++) pthread_join(s->thread[i], NULL);
    glsl_type_singleton_decref();
    mali_cache_close(s->cache);
    pthread_cond_destroy(&s->work), pthread_mutex_destroy(&s->lock), free(s);
}
