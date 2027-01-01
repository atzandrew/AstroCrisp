/* SPDX-License-Identifier: MIT */
/* kernel_access.h from a user's side: the same questions to both of its sides, kernel_mach.c on the stand-in for the driver and kernel_panfrost.c, which have to
 * answer them alike (build.sh without and with -p). Jobs that do something are in native_questions and in each part's tests. */
#include <pthread.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "kernel_access.h"

static struct g57k *k;
static uint64_t base; /* from here on all addresses are free */
#ifdef PANFROST
uint64_t panfrost_base(const struct g57k *k); /* of kernel_panfrost.c: where its large buffer is */
#endif

static enum g57k_result memory(uint64_t at, uint64_t bytes, enum g57_kind kind, enum g57_cpu cpu, struct g57_memory_made *m) { return g57k_memory(k, base + at, bytes, kind, cpu, m); }
static enum g57k_result submit(uint32_t queue, unsigned waits, const struct g57_point *wait, unsigned signals, const struct g57_point *signal, uint64_t *number) {
    const struct g57k_submission s = {.head = {.queue = queue, .waits = waits, .signals = signals}, .wait = wait, .signal = signal};
    return g57k_submit(k, &s, number);
}
static enum g57k_result reached(uint32_t timeline, uint64_t value, uint64_t us) { return g57k_wait(k, &(struct g57_point){timeline, G57_REACHED, value}, 1, true, us); }

static void memories(void) {
    struct g57_memory_made a, b;
    enum g57_purge before;
    CHECK(!memory(0, G57_PAGE * 2, G57_DATA, G57_WRITE_COMBINED, &a) && a.cpu && a.bytes == G57_PAGE * 2 && a.handle);
    CHECK(((uint8_t *)(uintptr_t)a.cpu)[G57_PAGE] == 0), memset((void *)(uintptr_t)a.cpu, 7, a.bytes);
    CHECK(memory(G57_PAGE, G57_PAGE, G57_DATA, G57_CACHED, &b) == G57K_REFUSED && !b.handle); /* somebody is there */
    CHECK(memory(G57_PAGE * 2 + 1, G57_PAGE, G57_DATA, G57_CACHED, &b) == G57K_REFUSED);
    CHECK(memory(G57_PAGE * 2, 100, G57_DATA, G57_CACHED, &b) == G57K_REFUSED);
    CHECK(memory(G57_PAGE * 2, 0, G57_DATA, G57_CACHED, &b) == G57K_REFUSED);
    CHECK(!memory(G57_PAGE * 3, G57_PAGE, G57_DATA, G57_NO_CPU, &b) && !b.cpu && b.handle && b.handle != a.handle);
    CHECK(!g57k_purge(k, a.handle, G57_PURGE_ASK, &before) && before == G57_PURGE_KEEP);
    CHECK(!g57k_purge(k, a.handle, G57_PURGE_VOLATILE, &before) && before == G57_PURGE_KEEP);
    CHECK(!g57k_purge(k, a.handle, G57_PURGE_KEEP, &before) && before != G57_PURGE_KEEP);
    CHECK(g57k_purge(k, 12345, G57_PURGE_ASK, &before) == G57K_REFUSED);
    g57k_free(k, a.handle), g57k_free(k, b.handle);
    enum g57k_result r;
    for (int i = 0; (r = memory(0, G57_PAGE * 2, G57_DATA, G57_WRITE_COMBINED, &a)) == G57K_BUSY && i < 2000; i++) usleep(1000);
    CHECK(!r && ((uint8_t *)(uintptr_t)a.cpu)[G57_PAGE] == 0); /* the same place again, and zero */
    g57k_free(k, a.handle), g57k_free(k, a.handle);
    uint32_t heap;
    CHECK(g57k_heap(k, base + (64 << 20) + G57_PAGE, 4 << 20, &heap) == G57K_REFUSED);
    CHECK(!g57k_heap(k, base + (64 << 20), 4 << 20, &heap) && heap), g57k_free(k, heap);
}

static uint32_t late_timeline;
static void *later(void *x) { return usleep(30000), g57k_signal(k, late_timeline, 5), NULL; }
static void orders(void) {
    const volatile struct g57_queue_page *p, *p2;
    const volatile uint64_t *v, *w;
    uint32_t q, q2, t, u;
    uint64_t n;
    CHECK(!g57k_queue(k, G57_NORMAL, &q, &p) && !g57k_queue(k, G57_BACKGROUND, &q2, &p2) && !g57k_timeline(k, &t, &v) && !g57k_timeline(k, &u, &w));
    CHECK(g57k_queue(k, G57_HIGHEST_PRIORITY, &(uint32_t){0}, &(const volatile struct g57_queue_page *){0}) == G57K_REFUSED);
    for (uint64_t i = 1; i <= 200; i++) CHECK(!submit(q, 0, NULL, 1, &(struct g57_point){t, 0, i}, &n) && n == i && !reached(q, i, ~0ull));
    CHECK(!reached(t, 200, 1000000) && *v == 200 && p->finished == 200 && p->admitted == 200);
    CHECK(p->record[200 % G57_RECORDS].number == 200 && p->record[200 % G57_RECORDS].result == G57_OK);

    /* q waits for u, q2 for q's number: nothing moves before u does */
    CHECK(!submit(q, 1, &(struct g57_point){u, 0, 5}, 1, &(struct g57_point){t, 0, 300}, &n) && n == 201);
    CHECK(!submit(q, 0, NULL, 0, NULL, &n) && n == 202);
    CHECK(!submit(q2, 1, &(struct g57_point){q, 0, 202}, 0, NULL, &n) && n == 1);
    CHECK(reached(q2, 1, 20000) == G57K_TIMED_OUT && p->finished == 200 && p2->finished == 0);
    CHECK(g57k_wait(k, &(struct g57_point){q, G57_ADMITTED, 201}, 1, true, 1000) == G57K_TIMED_OUT);
    const struct g57_point both[] = {{q2, 0, 1}, {t, 0, 200}};
    CHECK(!g57k_wait(k, both, 2, false, 0) && g57k_wait(k, both, 2, true, 1000) == G57K_TIMED_OUT);
    CHECK(!g57k_signal(k, u, 4) && reached(q, 201, 10000) == G57K_TIMED_OUT);
    pthread_t thread;
    late_timeline = u, pthread_create(&thread, NULL, later, NULL);
    CHECK(!g57k_wait(k, both, 2, true, 5000000) && p->finished == 202 && p->admitted == 202);
    CHECK(!reached(t, 300, 1000000) && *v == 300);
    pthread_join(thread, NULL);
    CHECK(!g57k_signal(k, u, 3) && *w == 5); /* never back */

    /* what is refused */
    CHECK(submit(q, 1, &(struct g57_point){q, 0, 1}, 0, NULL, &n) == G57K_REFUSED); /* itself */
    CHECK(submit(q, 0, NULL, 1, &(struct g57_point){q2, 0, 1}, &n) == G57K_REFUSED); /* a queue can't be signalled */
    CHECK(submit(t, 0, NULL, 0, NULL, &n) == G57K_REFUSED && submit(9999, 0, NULL, 0, NULL, &n) == G57K_REFUSED);
    CHECK(g57k_wait(k, &(struct g57_point){t, G57_ADMITTED, 1}, 1, true, 0) == G57K_REFUSED); /* only a queue admits */
    struct g57_item item = {.kind = G57_COMPUTE, .first = base + 64};
    struct g57k_submission s = {.head = {.queue = q, .items = 1}, .item = &item};
    CHECK(g57k_submit(k, &s, &n) == G57K_REFUSED); /* a chain that isn't aligned */
    item.first = base + 128, item.after = 1;
    CHECK(g57k_submit(k, &s, &n) == G57K_REFUSED); /* after itself */
    item.after = 0, item.fragment = base + 128;
    CHECK(g57k_submit(k, &s, &n) == G57K_REFUSED);
    item = (struct g57_item){.kind = G57_PASS, .first = base + 128, .fragment = base + 128};
    CHECK(g57k_submit(k, &s, &n) == G57K_REFUSED); /* no heap */
    CHECK(!submit(q, 0, NULL, 0, NULL, &n) && n == 203); /* and no number is lost */

    /* full, and a queue that is freed with work in it: what waits is cancelled, and its signals are raised all the same */
    unsigned given = 0;
    while (given < 1000 && !submit(q, 1, &(struct g57_point){u, 0, 6}, 1, &(struct g57_point){t, 0, 400 + given}, &n)) given++;
    CHECK(given >= G57_UNFINISHED - 1 && given <= G57_UNFINISHED);
    CHECK(submit(q, 0, NULL, 0, NULL, &n) == G57K_FULL && reached(t, 400, 1000) == G57K_TIMED_OUT);
    g57k_free(k, q);
    CHECK(reached(q, 1, 0) == G57K_REFUSED && !reached(t, 400 + given - 1, 5000000) && *w == 5);
    g57k_free(k, q2), g57k_free(k, t), g57k_free(k, u);
}

/* A job that does nothing: enough to see when it began */
static void turns(void) {
    const volatile struct g57_queue_page *p, *p2;
    const volatile uint64_t *v;
    struct g57_memory_made a, b;
    uint32_t q, q2, t;
    uint64_t n;
    CHECK(!g57k_queue(k, G57_BACKGROUND, &q, &p) && !g57k_queue(k, G57_NORMAL, &q2, &p2) && !g57k_timeline(k, &t, &v) && !memory(0, G57_PAGE, G57_DATA, G57_WRITE_COMBINED, &a));
    for (int i = 0; i < 21; i++) ((uint32_t *)(uintptr_t)a.cpu)[i * 32 + 4] = 1 << 1 | 1 << 16;
    for (int i = 0; i < 21; i++) { /* 20 that don't matter much, and then one that does; all may begin at the same moment */
        const struct g57_item item = {.kind = G57_COMPUTE, .first = base + (uint64_t)i * 128};
        const struct g57k_submission s = {.head = {.queue = i < 20 ? q : q2, .items = 1, .waits = 1}, .item = &item, .wait = &(struct g57_point){t, 0, 1}};
        CHECK(!g57k_submit(k, &s, &n));
    }
    g57k_free(k, a.handle); /* the work that waits still uses it */
    CHECK(memory(0, G57_PAGE, G57_DATA, G57_WRITE_COMBINED, &b) == G57K_BUSY && !b.handle);
    CHECK(!g57k_signal(k, t, 1) && !reached(q, 20, 5000000) && !reached(q2, 1, 5000000));
    CHECK(p->record[20].result == G57_OK && p2->record[1].result == G57_OK && p2->record[1].gpu_start);
    CHECK(p2->record[1].gpu_start <= p->record[2].gpu_start); /* at most one was before it */
    enum g57k_result r;
    for (int i = 0; (r = memory(0, G57_PAGE, G57_DATA, G57_WRITE_COMBINED, &b)) == G57K_BUSY && i < 2000; i++) usleep(1000);
    CHECK(!r), g57k_free(k, b.handle), g57k_free(k, q), g57k_free(k, q2), g57k_free(k, t);
}

int main(void) {
    CHECK(!g57k_open(0, G57_DRAW, &k) && k);
    const struct g57_info *const i = g57k_info(k);
    CHECK(i->version == G57_VERSION && i->cores == 0x50005 && i->threads == 1024 && i->memory_limit);
    base = 8ull << 30;
#ifdef PANFROST
    base = panfrost_base(k);
#endif
    memories(), orders(), turns();
    struct g57_counters c;
    if (!g57k_counters(k, &c)) CHECK(c.queues == 0 && c.objects == 0);
    g57k_close(k);
    /* closed with work that waits */
    CHECK(!g57k_open(0, G57_DRAW, &k));
    const volatile struct g57_queue_page *p;
    const volatile uint64_t *v;
    uint32_t q, t;
    uint64_t n;
    CHECK(!g57k_queue(k, G57_NORMAL, &q, &p) && !g57k_timeline(k, &t, &v) && !submit(q, 1, &(struct g57_point){t, 0, 1}, 0, NULL, &n));
    g57k_close(k);
    return check_end("access");
}
