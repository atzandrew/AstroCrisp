/* SPDX-License-Identifier: MIT */
/* The same random programs over our real scheduler: kernel_mach.c and gpu/native/test/fake_g57.cpp, whose GPU takes what was given last first and works late. Units
 * are C functions on its thread, and they look at real memory: what the CPU wrote before has to be there for the GPU, and afterwards the other way round.
 *   commands_sched_test [COMMAND BUFFERS [FIRST SEED]] */
#include "fake_g57.h"

#include "commands_program.h"

static const bool kernel_shows_all = false;
static uint32_t port[EVENTS];
static struct g57m_piece jobs, pieces[ROOTS];
static uint64_t shadow[RESOURCES * 4 + 8]; /* the first word of each block, as it has to be */
static uint8_t surface_bytes[ROOTS][4 * BLOCK] __attribute__((aligned(BLOCK)));

bool fake_surface_memory(uint32_t surface, void **at, uint64_t *bytes) { return *at = surface_bytes[surface % ROOTS], *bytes = sizeof(surface_bytes[0]), surface < ROOTS; }

static uint64_t kernel_event_value(uint32_t e) { return fake_event_value(port[e]); }
static void kernel_signal_event(uint32_t e, uint64_t value) { fake_event_signal(port[e], value); }
static bool kernel_step(void) { return false; }

static void *(*reach)(uint64_t gpu, uint64_t bytes, bool writes);
static void touch(const struct g57m_resource *r, uint32_t from, uint32_t blocks, uint32_t access, uint32_t n) {
    for (uint32_t k = 0; k < blocks; k++) {
        const uint32_t block = block_of[r - resources] + from + k;
        uint64_t *const at = reach(r->gpu + (uint64_t)(from + k) * BLOCK, 8, access & G57_WRITES);
        if (!at) { RIGHT(at, "unit %u can't reach its memory", n); return; }
        if (access & G57_READS) RIGHT(*at == shadow[block], "unit %u finds %llx in block %u, not %llx", n, (unsigned long long)*at, block, (unsigned long long)shadow[block]);
        if (access & G57_WRITES) *at = shadow[block] = ++now << 16 | n;
    }
}
static void run_unit(uint64_t n, void *(*at)(uint64_t gpu, uint64_t bytes, bool writes)) {
    pthread_mutex_lock(&world);
    const struct unit *const u = &units[n];
    const struct buffer *const b = &buffers[u->buffer];
    reach = at;
    unit_begins((uint32_t)n);
    for (uint32_t i = 0; i < u->uses; i++) touch(&resources[u->use[i].resource], u->use[i].offset, u->use[i].blocks, resources[u->use[i].resource].writable ? u->use[i].access : G57_READS, (uint32_t)n);
    for (uint32_t i = 0; b->listed && i < lists[b->list]->count; i++) touch(lists[b->list]->resource[i], 0, (uint32_t)(lists[b->list]->resource[i]->bytes / BLOCK), G57_READS, (uint32_t)n);
    unit_ends((uint32_t)n, !u->fails);
    pthread_mutex_unlock(&world);
}
static uint64_t kernel_chain(uint32_t unit) { /* a unit that fails has a job of no kind behind it */
    uint32_t *const w = (uint32_t *)((char *)jobs.cpu + (uint64_t)unit * 256);
    const uint64_t at = jobs.gpu + (uint64_t)unit * 256, next = units[unit].fails ? at + 128 : 0;
    const fake_g57_job job = run_unit;
    memset(w, 0, 256);
    w[4] = 127 << 1, memcpy(w + 6, &next, 8), memcpy(w + 8, &job, 8), w[10] = unit;
    return at;
}
static void memory_of(uint32_t n, struct g57m_resource *r) {
    if (r->surface) {
        struct g57_memory_made made;
        r->gpu = (1ull << 44) + n * (4ull << 20);
        CHECK(g57k_surface(device.kernel, r->gpu, r->surface, true, &made) == G57K_OK, "no surface");
        r->handle = made.handle, r->cpu = surface_bytes[n];
        return;
    }
    CHECK(g57m_take(&device, r->cached ? G57M_SHARED : G57M_COMBINED, r->bytes, BLOCK, &pieces[n]), "no memory");
    r->handle = pieces[n].handle, r->gpu = pieces[n].gpu, r->offset = pieces[n].offset, r->cpu = pieces[n].cpu;
}
static uint64_t *word_of(uint32_t root, uint32_t k) { return (uint64_t *)((char *)resources[root].cpu + k * BLOCK); }

/* One unit with more ranges than three submissions have (B4), and with more surfaces than one has */
static const uint32_t kMany = 2500;
static struct g57m_resource *many;
static uint32_t wrong_bytes;
static void run_many(uint64_t n, void *(*at)(uint64_t gpu, uint64_t bytes, bool writes)) {
    for (uint32_t i = 0; i < kMany; i++) {
        uint64_t *const p = at(many[i].gpu, 8, true);
        if (!p || *p != 1000 + i) wrong_bytes++;
        if (p) *p = 5000 + i;
    }
}
static void many_ended(struct g57m_commands *c) {
    pthread_mutex_lock(&world);
    buffers[0].end = c->end, done_count++;
    for (uint32_t i = 0; i < kMany && many; i++) wrong_bytes += *(uint64_t *)many[i].cpu != 5000 + i; /* at once, as a handler may do */
    pthread_mutex_unlock(&world);
    g57m_commands_empty(c);
}
static void many_scheduled(struct g57m_commands *c) {}
static const struct g57m_queue_calls many_calls = {many_scheduled, many_ended};
static void send_one(struct g57m_queue *q, const struct g57m_use *use, uint32_t uses, fake_g57_job job, uint32_t split) {
    struct g57m_commands *c = g57m_commands_make(q, true);
    for (uint32_t i = 0; i < split; i++) {
        struct g57m_unit u = {.item.kind = G57_COMPUTE, .use = use + i * (uses / split), .uses = uses / split, .encoder = i};
        u.item.first = kernel_chain(i);
        memcpy((char *)jobs.cpu + i * 256 + 32, &job, 8);
        g57m_add_unit(c, &u);
    }
    buffer_count = 1, done_count = 0;
    g57m_submit(q, &c, 1), g57m_drop(c);
    CHECK(finish(10000000), "it doesn't end");
}
static void run_nothing(uint64_t n, void *(*at)(uint64_t gpu, uint64_t bytes, bool writes)) {}
static void too_many(void) {
    struct g57m_queue *const q = g57m_queue_make(&device, &many_calls, NULL, false);
    struct g57m_use *const use = calloc(kMany, sizeof(*use));
    struct g57m_piece *const p = calloc(kMany, sizeof(*p));
    memset(units, 0, sizeof(units[0]) * 8);
    many = calloc(kMany, sizeof(*many));
    for (uint32_t i = 0; i < kMany; i++) {
        struct g57m_resource *const r = &many[i];
        g57m_object_init(&r->object, object_gone);
        CHECK(g57m_take(&device, G57M_SHARED, BLOCK, BLOCK, &p[i]), "no memory");
        r->device = &device, r->root = r, r->gpu = p[i].gpu, r->cpu = p[i].cpu, r->handle = p[i].handle, r->offset = p[i].offset, r->bytes = BLOCK, r->tracked = r->cached = r->writable = true;
        *(uint64_t *)r->cpu = 1000 + i;
        use[i] = (struct g57m_use){.resource = r, .access = 3};
    }
    send_one(q, use, kMany, run_many, 1);
    CHECK(!buffers[0].end.result && !buffers[0].end.error, "result %u, error %u %s", buffers[0].end.result, buffers[0].end.error, buffers[0].end.why ? buffers[0].end.why : "");
    CHECK(!wrong_bytes, "%u of %u buffers without what was written before or after", wrong_bytes, kMany);
    for (uint32_t i = 0; i < kMany; i++) g57m_give_now(&device, &p[i]);
    struct g57m_resource *const all = many;
    many = NULL;
    /* 300 surfaces: too many for one unit, and fine for two */
    for (uint32_t i = 0; i < 300; i++) {
        struct g57_memory_made made;
        all[i].gpu = (1ull << 45) + i * (1ull << 20), all[i].surface = 1, all[i].cached = false;
        CHECK(g57k_surface(device.kernel, all[i].gpu, 1, true, &made) == G57K_OK, "no surface");
        all[i].handle = made.handle;
    }
    send_one(q, use, 300, run_nothing, 1);
    CHECK(buffers[0].end.error == G57M_UNSUPPORTED, "300 surfaces in one encoder: error %u", buffers[0].end.error);
    send_one(q, use, 300, run_nothing, 2);
    CHECK(!buffers[0].end.error && !buffers[0].end.result, "300 surfaces in two encoders: %u, %u", buffers[0].end.error, buffers[0].end.result);
    for (uint32_t i = 0; i < 300; i++) g57k_free(device.kernel, all[i].handle);
    g57m_drop(q), free(use), free(p), free(all);
}

int main(int count, char **argument) {
    const uint64_t wanted = count > 1 ? strtoull(argument[1], NULL, 0) : 20000;
    uint64_t done = 0;
    if (g57k_open(0, G57_DRAW, &device.kernel) || !(device.info = g57k_info(device.kernel)) || !g57m_memory_open(&device, 0) || !g57m_order_open(&device)) return 2;
    make_resources(memory_of);
    CHECK(g57m_take(&device, G57M_JOBS, UNITS * 256, BLOCK, &jobs), "no memory");
    too_many();
    for (seed_now = count > 2 ? (uint32_t)strtoul(argument[2], NULL, 0) : 1; done < wanted; seed_now++) {
        chance_state = seed_now * 0x9e3779b97f4a7c15ull | 1;
        fake_g57_set(&(struct fake_g57_settings){.newest_first = any(4) != 0, .quiet_us = 50, .late_us = any(3) ? 0 : any(200)});
        pthread_mutex_lock(&world);
        random_program(1 + any(any(10) ? 60 : BUFFERS), any(30) ? 1 + any(5) : QUEUES);
        for (uint32_t i = 0; i < ROOTS; i++)
            for (uint32_t k = 0; k < 4; k++) *word_of(i, k) = shadow[block_of[i] + k] = ++now << 16 | 0xffff; /* by the CPU */
        pthread_mutex_unlock(&world);
        for (uint32_t i = 0; i < EVENTS; i++) port[i] = fake_event_new(), events[i] = g57m_event_make(&device, port[i]);
        if (!run_program()) return check_end("commands over the real scheduler");
        for (uint32_t i = 0; i < ROOTS; i++)
            for (uint32_t k = 0; k < 4; k++) RIGHT(*word_of(i, k) == shadow[block_of[i] + k], "the CPU finds %llx in block %u of %u, not %llx", (unsigned long long)*word_of(i, k), k, i, (unsigned long long)shadow[block_of[i] + k]);
        for (uint32_t i = 0; i < EVENTS; i++) g57m_drop(events[i]), fake_event_free(port[i]);
        done += buffer_count;
        atomic_fetch_add(&checks_done, 1);
    }
    g57m_order_close(&device);
    printf("%llu command buffers\n", (unsigned long long)done);
    return check_end("commands over the real scheduler");
}
