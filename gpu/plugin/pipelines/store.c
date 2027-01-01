/* SPDX-License-Identifier: MIT */
/* The part of the device that compiles: the service, and the driver's own kernels, each made when first needed and kept */
#include <stdlib.h>
#include <string.h>

#include "build_id.h"
#include "mali_builtin.h"
#include "mali_guard.h"
#include "pipelines.h"

struct g57m_builtin_kept {
    struct g57m_builtin_kept *next;
    const struct g57m_builtin *of;
    struct g57m_compute_pipeline *p;
    bool making;
    _Alignas(16) uint8_t parameter[];
};

bool g57m_pipelines_open(struct g57m_device *d, const char *cache_folder) {
    struct g57m_pipelines *const all = calloc(1, sizeof(*all));
    uint8_t build[32];
    if (!all) return false;
    /* without a name for this build nothing may be kept */
    if (!(all->service = mali_service_make(g57m_build_id(build) ? cache_folder : NULL, build))) return free(all), false;
    pthread_mutex_init(&all->lock, NULL), pthread_cond_init(&all->made, NULL);
    return d->pipelines = all, true;
}
void g57m_pipelines_close(struct g57m_device *d) {
    struct g57m_pipelines *const all = d->pipelines;
    if (!all) return;
    for (struct g57m_builtin_kept *k = all->first, *next; k; k = next) next = k->next, g57m_drop(k->p), free(k);
    mali_service_free(all->service);
    if (all->compiler) all->compiler_gone(all->compiler);
    pthread_cond_destroy(&all->made), pthread_mutex_destroy(&all->lock);
    free(all), d->pipelines = NULL;
}

/* On a thread of its own: the compiler needs more stack than a program's thread may have */
struct making { struct g57m_device *device; struct g57m_builtin_kept *kept; struct g57m_compute_pipeline *p; };
static void make(void *making) {
    struct making *const m = making;
    struct mali_binary *const b = calloc(1, sizeof(*b));
    struct nir_shader *const nir = b ? m->kept->of->make(m->kept->parameter) : NULL;
    char err[200];
    if (!b) return;
    b->references = 1;
    if (!nir || !mali_builtin_compile(nir, &b->function[0], err, sizeof(err))) { mali_binary_release(b); return; }
    b->functions = 1, b->max_threads = b->plain_threads = MAX2(b->function[0].group[0] * b->function[0].group[1] * b->function[0].group[2], 1);
    m->p = g57m_compute_pipeline_make(m->device, b, NULL);
}
static void *make_guarded(void *making) {
    char why[200];
    return mali_guarded(make, making, why, sizeof(why)), NULL;
}
const struct g57m_compute_pipeline *g57m_builtin(struct g57m_device *d, const struct g57m_builtin *of, const void *parameter) {
    struct g57m_pipelines *const all = d->pipelines;
    struct g57m_builtin_kept *k;
    pthread_mutex_lock(&all->lock);
    for (k = all->first; k; k = k->next) if (k->of == of && !memcmp(k->parameter, parameter, of->parameter_bytes)) break;
    if (!k && (k = calloc(1, sizeof(*k) + of->parameter_bytes))) {
        k->of = of, k->next = all->first, all->first = k;
        if (of->parameter_bytes) memcpy(k->parameter, parameter, of->parameter_bytes);
    }
    while (k && k->making) pthread_cond_wait(&all->made, &all->lock);
    if (k && !k->p) { /* also if there was no memory the last time */
        struct making m = {d, k, NULL};
        pthread_attr_t a;
        pthread_t t;
        k->making = true;
        pthread_mutex_unlock(&all->lock);
        if (!pthread_attr_init(&a)) {
            if (!pthread_attr_setstacksize(&a, 8 << 20) && !pthread_create(&t, &a, make_guarded, &m)) pthread_join(t, NULL);
            pthread_attr_destroy(&a);
        }
        pthread_mutex_lock(&all->lock);
        k->p = m.p, k->making = false;
        pthread_cond_broadcast(&all->made);
    }
    const struct g57m_compute_pipeline *const p = k ? k->p : NULL;
    pthread_mutex_unlock(&all->lock);
    return p;
}
