/* SPDX-License-Identifier: MIT */
/* The threads that wait for the kernel. One has up to 31 queues, each with its next end and its next admission, and a timeline of our own that wakes it when it
 * has to look at something else. They read results, send what was held back, and tell. They never run a program's code, and never wait for anything else.
 *
 * They run at the highest level that a program's own threads can have, as Metal's completion queues do. What they do takes microseconds, and whoever waits for a
 * command buffer, by a handler or in waitUntilCompleted, must not be held up by something of a lower level in between. */
#include "commands.h"
#include "../spi/commands.h"

static const uint64_t kAgain = 5000; /* in microseconds: when the kernel had no room, and maybe another device of the program has it */

struct watch { uint64_t end, admitted; };
/* With the lock: what has to wake us for this queue */
static struct watch wanted(const struct g57m_queue *q) {
    struct watch w = {0};
    if (q->read < q->sent) {
        uint64_t n = q->read + 1;
        const bool held = q->sent < q->given; /* then each end makes room. Else only the ends of command buffers are of interest */
        while (!held && n < q->sent && !q->ring[n & (q->room - 1)].last) n++;
        w.end = n;
    }
    for (uint64_t n = q->scheduled + 1; n <= q->sent && !w.admitted; n++)
        if (q->ring[n & (q->room - 1)].last) w.admitted = n;
    return w;
}
static uint32_t wake(struct g57m_waiter *w, struct g57_point *kick) {
    if (!w->sleeps) return 0;
    w->sleeps = false; /* once is enough */
    *kick = (struct g57_point){w->kick, G57_REACHED, ++w->kicks};
    return 1;
}
uint32_t g57m_waiter_kick(struct g57m_queue *q, struct g57_point kick[G57M_WAITERS]) {
    struct g57m_order *const o = q->device->order;
    uint32_t n = 0;
    if (o->gone) { /* everybody has to clear up */
        for (uint32_t i = 0; i < G57M_WAITERS; i++) n += wake(&o->waiter[i], &kick[n]);
        return n;
    }
    const struct watch w = wanted(q);
    const bool end = w.end && (!q->watch_end || q->watch_end > w.end), admitted = w.admitted && (!q->watch_admitted || q->watch_admitted > w.admitted);
    return end || admitted || q->full_since ? wake(&o->waiter[q->id % G57M_QUEUES / G57M_QUEUES_EACH], kick) : 0;
}

static void *run(void *argument) {
    struct g57m_waiter *const w = argument;
    struct g57m_order *const o = w->order;
    uint32_t refused = 0;
    for (;;) {
        struct g57m_queue *queue[G57M_QUEUES_EACH];
        struct g57_point point[G57_WAIT_POINTS];
        bool busy[G57M_QUEUES_EACH], full = false;
        uint32_t queues = 0, points = 0;
        pthread_mutex_lock(&o->lock);
        const uint32_t ids = o->ids;
        const bool over = w->stop || o->gone; /* after that the kernel answers nothing, and whoever still submits clears up alone */
        for (uint32_t i = w->index * G57M_QUEUES_EACH; i < (w->index + 1) * G57M_QUEUES_EACH && i < G57M_QUEUES; i++) {
            struct g57m_queue *const q = o->queue[i];
            /* One whose last reference has just gone still stands here until it gets the lock */
            uint32_t references = q ? atomic_load(&q->object.references) : 0;
            while (references && !atomic_compare_exchange_weak(&q->object.references, &references, references + 1)) {}
            if (!references) continue;
            g57m_queue_look(q);
            busy[queues] = q->news || q->sent < q->given;
            queue[queues++] = q;
        }
        pthread_mutex_unlock(&o->lock);
        for (uint32_t i = 0; i < queues; i++)
            if (busy[i]) g57m_queue_send(queue[i]), g57m_queue_tell(queue[i]);
        if (!over) {
            pthread_mutex_lock(&o->lock);
            point[points++] = (struct g57_point){w->kick, G57_REACHED, w->kicks + 1};
            for (uint32_t i = 0; i < queues; i++) {
                struct g57m_queue *const q = queue[i];
                const struct watch now = wanted(q);
                q->watch_end = now.end, q->watch_admitted = now.admitted;
                if (now.end) point[points++] = (struct g57_point){q->handle, G57_REACHED, now.end};
                if (now.admitted) point[points++] = (struct g57_point){q->handle, G57_ADMITTED, now.admitted};
                full |= q->full_since != 0;
            }
            w->sleeps = !o->gone && !w->stop && o->ids == ids; /* a queue that came meanwhile isn't among these */
            const bool sleeps = w->sleeps;
            pthread_mutex_unlock(&o->lock);
            /* Asleep it keeps nobody's queue. One with work that it waits for is kept by its command buffers */
            for (uint32_t i = 0; i < queues; i++) g57m_drop(queue[i]);
            const enum g57k_result r = sleeps ? g57k_wait(o->device->kernel, point, points, false, full ? kAgain : ~0ull) : G57K_OK;
            refused = r == G57K_REFUSED ? refused + 1 : 0; /* a queue may have gone just before the call */
            pthread_mutex_lock(&o->lock);
            w->sleeps = false;
            for (uint32_t i = w->index * G57M_QUEUES_EACH; i < (w->index + 1) * G57M_QUEUES_EACH && i < G57M_QUEUES; i++)
                if (o->queue[i]) o->queue[i]->watch_end = o->queue[i]->watch_admitted = 0;
            struct g57_point kick[G57M_WAITERS];
            uint32_t kicks = 0;
            if (!o->gone && (r == G57K_GONE || refused == 100)) {
                o->gone = true;
                for (uint32_t i = 0; i < G57M_WAITERS; i++) kicks += wake(&o->waiter[i], &kick[kicks]);
            }
            pthread_mutex_unlock(&o->lock);
            for (uint32_t i = 0; i < kicks; i++) g57k_signal(o->device->kernel, kick[i].timeline, kick[i].value);
        } else {
            for (uint32_t i = 0; i < queues; i++) g57m_drop(queue[i]);
            return NULL;
        }
    }
}

bool g57m_waiter_start(struct g57m_order *o, uint32_t place) {
    struct g57m_waiter *const w = &o->waiter[place / G57M_QUEUES_EACH];
    const volatile uint64_t *value;
    uint32_t kick = 0;
    pthread_attr_t a;
    pthread_mutex_lock(&o->lock);
    bool good = w->runs;
    pthread_mutex_unlock(&o->lock);
    if (good) return true;
    if (g57k_timeline(o->device->kernel, &kick, &value) != G57K_OK) return false;
    pthread_attr_init(&a);
    pthread_attr_set_qos_class_np(&a, QOS_CLASS_USER_INTERACTIVE, 0);
    pthread_mutex_lock(&o->lock);
    if (!w->runs) { /* nobody else was faster */
        w->order = o, w->index = place / G57M_QUEUES_EACH, w->kick = kick;
        if ((w->runs = !pthread_create(&w->thread, &a, run, w))) kick = 0;
    }
    good = w->runs;
    pthread_mutex_unlock(&o->lock);
    pthread_attr_destroy(&a);
    if (kick) g57k_free(o->device->kernel, kick);
    return good;
}
void g57m_waiters_stop(struct g57m_order *o) {
    for (uint32_t i = 0; i < G57M_WAITERS; i++) {
        struct g57m_waiter *const w = &o->waiter[i];
        if (!w->runs) continue;
        struct g57_point kick;
        pthread_mutex_lock(&o->lock);
        w->stop = true;
        const bool wakes = wake(w, &kick);
        pthread_mutex_unlock(&o->lock);
        if (wakes) g57k_signal(o->device->kernel, kick.timeline, kick.value);
        pthread_join(w->thread, NULL);
        g57k_free(o->device->kernel, w->kick);
    }
}
