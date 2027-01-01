/* SPDX-License-Identifier: MIT */
/* Our kernel driver (kext/g57) as a program sees it. No Mesa and no shaders: the GPU's work is "write value" jobs, which every slot takes.
 *
 * kernel_test [NAME...]: all, or the ones named. Each runs in a process of its own. As root it also looks at the driver's counters.
 * ROUNDS=n: n times as much (default 1). SECONDS=n: how long many programs run side by side (default 10) */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "g57_client.h"
#ifdef __APPLE__
#include <dlfcn.h>
#include <mach-o/dyld.h>
#else
#include "fake_g57.h"
#endif

extern char **environ;
static int bad;
static unsigned rounds = 1, seconds = 10;

__attribute__((format(printf, 2, 3))) static void say(const char *how, const char *format, ...) {
    va_list list;
    printf("  %-6s ", how), va_start(list, format), vprintf(format, list), va_end(list), putchar('\n'), fflush(stdout);
}
__attribute__((format(printf, 2, 3))) static bool check(bool good, const char *format, ...) {
    char text[300];
    va_list list;
    va_start(list, format), vsnprintf(text, sizeof(text), format, list), va_end(list);
    return say(good ? "ok" : "WRONG", "%s", text), bad |= !good, good;
}
static void same(const char *what, IOReturn got, IOReturn want) {
    if (got == want) check(true, "%s: %#x", what, (unsigned)got);
    else check(false, "%s: %#x and not %#x", what, (unsigned)got, (unsigned)want);
}
static void need(IOReturn r, int line) {
    if (r) say("WRONG", "line %d: %#x", line, (unsigned)r), exit(1);
}
#define NEED(x) need(x, __LINE__)
static uint64_t now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}
static uint32_t dice_state = 1;
static uint32_t dice(void) { return dice_state ^= dice_state << 13, dice_state ^= dice_state >> 17, dice_state ^= dice_state << 5; }

/* ---- the driver ---- */

enum { PAGE = G57_PAGE, JOB = 128 };
#define MAX(a, b) ((a) > (b) ? (a) : (b))
static io_connect_t gpu;
static uint32_t queue;
static const volatile struct g57_queue_page *page;
struct piece { uint64_t gpu, bytes; uint8_t *cpu; uint32_t handle; };

static void start(void) { NEED(g57_open(G57_DRAW, &gpu)), NEED(g57_queue_create(gpu, G57_NORMAL, &queue, &page)); }
static struct piece piece_at(io_connect_t c, uint64_t at, uint64_t bytes, uint32_t kind, uint32_t cpu) {
    struct g57_memory_made made;
    NEED(g57_memory_create(c, at, bytes, kind, cpu, &made));
    return (struct piece){at, made.bytes, (uint8_t *)(uintptr_t)made.cpu, made.handle};
}
/* Somewhere new, with a page behind its own (G57_DATA) where nothing is */
static uint64_t fresh(uint64_t bytes) {
    static _Atomic uint64_t next = 1ull << 32;
    return next += (bytes + 3 * PAGE - 1) & ~(uint64_t)(PAGE - 1), next - ((bytes + 3 * PAGE - 1) & ~(uint64_t)(PAGE - 1));
}
static struct piece piece(uint64_t bytes, uint32_t kind, uint32_t cpu) {
    bytes = (bytes + PAGE - 1) & ~(uint64_t)(PAGE - 1);
    return piece_at(gpu, fresh(bytes), bytes, kind, cpu);
}
static volatile uint64_t *cell(const struct piece *p, uint64_t n) { return (volatile uint64_t *)p->cpu + n; }

/* The words of Mesa's "Write Value Job" (v9.xml). Jobs beyond 65,535 have no number */
static void job(const struct piece *jobs, uint64_t n, uint64_t to, uint64_t value, uint64_t next) {
    volatile uint32_t *const w = (volatile uint32_t *)(jobs->cpu + n * JOB);
    const uint32_t word[16] = {0, 0, 0, 0, 2u << 1 | (uint32_t)(n < 65535 ? n + 1 : 0) << 16, 0, (uint32_t)next, (uint32_t)(next >> 32),
                               (uint32_t)to, (uint32_t)(to >> 32), 7 /* 64 bits */, 0, (uint32_t)value, (uint32_t)(value >> 32)};
    for (int i = 0; i < 16; i++) w[i] = word[i];
}
/* Jobs first .. first + n - 1 of a piece: number i writes value + i to the address 'to' + i * step. Returns the chain */
static uint64_t chain(const struct piece *jobs, uint64_t first, uint64_t n, uint64_t to, uint64_t step, uint64_t value) {
    for (uint64_t i = 0; i < n; i++) job(jobs, first + i, to + i * step, value + i, i + 1 < n ? jobs->gpu + (first + i + 1) * JOB : 0);
    return jobs->gpu + first * JOB;
}
static uint64_t one(const struct piece *jobs, uint64_t n, uint64_t to, uint64_t value) { return chain(jobs, n, 1, to, 0, value); }

static struct g57_request *request(uint32_t to) { /* empty, and always the same one */
    static struct g57_request q;
    q.head = (struct g57_submit){.version = G57_VERSION, .queue = to};
    return &q;
}
static struct g57_item *item(struct g57_request *q, struct g57_item i) { return q->item[q->head.items] = i, &q->item[q->head.items++]; }
static void waits(struct g57_request *q, uint32_t timeline, uint64_t value) { q->wait[q->head.waits++] = (struct g57_point){.timeline = timeline, .value = value}; }
static void signals(struct g57_request *q, uint32_t timeline, uint64_t value) { q->signal[q->head.signals++] = (struct g57_point){.timeline = timeline, .value = value}; }
static void range(struct g57_request *q, const struct piece *p, uint32_t access, uint64_t offset, uint64_t bytes) { q->range[q->head.ranges++] = (struct g57_range){p->handle, access, offset, bytes}; }
static uint64_t submit(const struct g57_request *q) {
    uint64_t number;
    NEED(g57_submit_request(gpu, q, &number));
    return number;
}
static IOReturn wait_queue(uint32_t which, uint64_t number, uint64_t ms) { return g57_wait_for(gpu, &(struct g57_point){.timeline = which, .value = number}, 1, true, ms * 1000); }
static struct g57_record finish(uint32_t which, const volatile struct g57_queue_page *of, uint64_t number) {
    NEED(wait_queue(which, number, 20000));
    return g57_record_of(of, number);
}
static struct g57_record run(const struct g57_request *q) { return finish(queue, page, submit(q)); }
static struct g57_item compute(uint64_t first) { return (struct g57_item){.kind = G57_COMPUTE, .first = first}; }
static struct g57_item pass_of(uint64_t first, uint64_t fragment, uint32_t heap) { return (struct g57_item){.kind = G57_PASS, .first = first, .fragment = fragment, .heap = heap}; }
static struct g57_record run_item(struct g57_item i) {
    struct g57_request *q = request(queue);
    return item(q, i), run(q);
}

/* A job that must work, whatever was before. In memory of its own */
static bool works(void) {
    static struct piece p;
    static uint64_t value = 0x4153544f00000000ull;
    if (!p.cpu) p = piece(PAGE, G57_DATA, G57_WRITE_COMBINED);
    *cell(&p, 100) = 0, value++;
    return !run_item(compute(one(&p, 0, p.gpu + 800, value))).result && *cell(&p, 100) == value;
}
/* How many jobs in a chain take the GPU about so long. At most 256 MB of them */
static uint64_t jobs_for(unsigned ms) {
    static double each;
    if (!each) {
        enum { N = 20000 };
        const struct piece p = piece(N * JOB + 8, G57_DATA, G57_WRITE_COMBINED);
        const struct g57_record r = run_item(compute(chain(&p, 0, N, p.gpu + N * JOB, 0, 0)));
        NEED(r.result);
        each = (double)(r.gpu_end - r.gpu_start + 1) / N;
        NEED(g57_free(gpu, p.handle));
    }
    const double n = ms * 1000.0 / each;
    return n > 2000000 ? 2000000 : (uint64_t)n + 1;
}

/* A queue that is freed counts until its submissions are done */
static IOReturn queue_later(uint32_t *handle, const volatile struct g57_queue_page **to) {
    IOReturn r;
    for (const uint64_t began = now_us(); (r = g57_queue_create(gpu, G57_NORMAL, handle, to)) == G57_NO_RESOURCES && now_us() - began < 5000000;) usleep(100);
    return r;
}
/* Only for root */
static bool counters(struct g57_counters *to) {
    static io_connect_t c;
    return (c || !g57_open(G57_MEASURE, &c)) && !g57_counters_of(c, to);
}
/* What is there now goes back to what was there before, once the driver has tidied up */
static void nothing_left(const struct g57_counters *before, const char *after) {
    struct g57_counters c = {0};
    const uint64_t began = now_us();
    bool good = false;
    while (!good && now_us() - began < 2000000) {
        if (!counters(&c)) return say("info", "not root: nobody looks whether anything is left after %s", after);
        good = c.programs == before->programs && c.connections == before->connections && c.queues == before->queues && c.objects == before->objects && c.bytes == before->bytes && !c.retiring;
        if (!good) usleep(1000);
    }
    check(good, "after %s: %lld programs, %lld connections, %lld queues, %lld objects, %lld bytes more than before, %llu leaving; %llu us", after, (long long)(c.programs - before->programs),
          (long long)(c.connections - before->connections), (long long)(c.queues - before->queues), (long long)(c.objects - before->objects), (long long)(c.bytes - before->bytes),
          (unsigned long long)c.retiring, (unsigned long long)(now_us() - began));
}

/* ---- other processes ---- */

static const char *self;
/* This program again, as 'role'. 'to': what it reads from, or NULL */
static pid_t spawn(const char *role, const char *argument, int *to) {
    pid_t pid = -1;
    int ends[2] = {-1, -1};
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (to) {
        if (pipe(ends)) exit(1);
        posix_spawn_file_actions_adddup2(&actions, ends[0], 0), posix_spawn_file_actions_addclose(&actions, ends[1]);
        *to = ends[1];
    }
    fflush(stdout);
    if (posix_spawn(&pid, self, &actions, NULL, (char *[]){(char *)self, (char *)role, (char *)argument, NULL}, environ)) perror("posix_spawn"), exit(1);
    posix_spawn_file_actions_destroy(&actions);
    if (to) close(ends[0]);
    return pid;
}
static int ended(pid_t pid) { /* 0: well */
    int status = -1;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return status;
}

/* ---- without jobs ---- */

static void t_info(void) {
    struct g57_info i;
    start(), NEED(g57_info_of(gpu, &i));
    say("info", "GPU %#x, cores %#x, tiler %#x, memory %#x, core features %#x, threads %u, in a group %u, thread features %#x, stacks %u", i.gpu_id, i.cores, i.tiler_features, i.memory_features,
        i.core_features, i.threads, i.group_threads, i.thread_features, i.stacks);
    say("info", "textures %#x %#x %#x %#x; %llu MB for a program, %llu in one piece", i.texture_features[0], i.texture_features[1], i.texture_features[2], i.texture_features[3],
        (unsigned long long)i.memory_limit >> 20, (unsigned long long)i.largest_memory >> 20);
    check(i.version == G57_VERSION && i.gpu_id >> 16 == 0x9093 && i.cores == 0x50005, "version %u, a G57 with four cores", i.version);
    check(i.memory_limit >= 256 << 20 && i.largest_memory && i.largest_memory <= i.memory_limit, "the limits make sense");
}

static void t_memory(void) {
    static const char *const KIND[] = {"data", "tables", "code"}, *const CPU[] = {"not for the CPU", "cached", "write-combined"};
    struct g57_memory_made made;
    start();
    for (uint32_t kind = G57_DATA; kind <= G57_CODE; kind++) for (uint32_t cpu = G57_NO_CPU; cpu <= G57_WRITE_COMBINED; cpu++) {
        const struct piece p = piece(3 * PAGE, kind, cpu);
        bool zero = true, kept = true;
        for (uint64_t i = 0; p.cpu && i < p.bytes / 8; i++) zero &= !*cell(&p, i), *cell(&p, i) = i * 0x100000001ull;
        for (uint64_t i = 0; p.cpu && i < p.bytes / 8; i++) kept &= *cell(&p, i) == i * 0x100000001ull;
        check(!p.cpu == (cpu == G57_NO_CPU) && p.bytes == 3 * PAGE && zero && kept, "%s, %s: zero, and keeps what is written", KIND[kind], CPU[cpu]);
    }
    const struct piece there = piece(4 * PAGE, G57_DATA, G57_CACHED);
    static const struct { const char *what; uint64_t address, bytes; uint32_t kind, cpu; } NO[] = {
        {"address 0", 0, PAGE, 0, 1}, {"below the lowest", G57_LOWEST - PAGE, PAGE, 0, 1}, {"at the end", G57_HIGHEST, PAGE, 0, 1}, {"over the end", G57_HIGHEST - PAGE, 2 * PAGE, 0, 1},
        {"over 2^64", 0xffffffffffffc000ull, 2 * PAGE, 0, 1}, {"no bytes", G57_LOWEST, 0, 0, 1}, {"4 KB", G57_LOWEST, 4096, 0, 1}, {"an odd size", G57_LOWEST, PAGE + 1, 0, 1},
        {"an odd address", G57_LOWEST + 4096, PAGE, 0, 1}, {"nearly 2^64 bytes", G57_LOWEST, 0xffffffffffffc000ull, 0, 1}, {"a fourth kind", G57_LOWEST, PAGE, 3, 1}, {"another cache", G57_LOWEST, PAGE, 0, 3}};
    for (unsigned i = 0; i < sizeof(NO) / sizeof(*NO); i++) same(NO[i].what, g57_memory_create(gpu, NO[i].address, NO[i].bytes, NO[i].kind, NO[i].cpu, &made), kIOReturnBadArgument);
    same("the same place again", g57_memory_create(gpu, there.gpu, there.bytes, 0, 1, &made), kIOReturnBadArgument);
    same("over its beginning", g57_memory_create(gpu, there.gpu - PAGE, 2 * PAGE, 0, 1, &made), kIOReturnBadArgument);
    same("over its last page", g57_memory_create(gpu, there.gpu + 3 * PAGE, PAGE, 0, 1, &made), kIOReturnBadArgument);
    (void)piece_at(gpu, G57_LOWEST, PAGE, 0, 1), (void)piece_at(gpu, G57_HIGHEST - PAGE, PAGE, G57_TABLES, 1);
    same("data in the last page, without room for the page behind", g57_memory_create(gpu, G57_HIGHEST - 3 * PAGE, 3 * PAGE, 0, 1, &made), kIOReturnBadArgument);
    check(true, "the first and the last page can be had");

    /* Freeing doesn't wait, so a place is only free a moment later, and "busy" until then */
    const uint64_t at = fresh(PAGE);
    uint64_t longest = 0, busy = 0;
    bool zero = true;
    for (unsigned n = 0; n < 1000 * rounds; n++) {
        const uint64_t began = now_us();
        IOReturn r;
        while ((r = g57_memory_create(gpu, at, PAGE, 0, G57_CACHED, &made)) == kIOReturnBusy && now_us() - began < 1000000) busy++, usleep(20);
        NEED(r);
        uint64_t *const p = (uint64_t *)(uintptr_t)made.cpu;
        const uint64_t took = now_us() - began;
        zero &= !p[0] && !p[PAGE / 8 - 1], p[0] = p[PAGE / 8 - 1] = ~0ull, longest = took > longest ? took : longest;
        NEED(g57_free(gpu, made.handle));
    }
    check(zero, "%u times at the same place: always zero again. Busy %llu times, %llu us at most", 1000 * rounds, (unsigned long long)busy, (unsigned long long)longest);
}

/* Every call with what it doesn't want */
static void t_calls(void) {
    static const uint32_t IN[G57_CALLS] = {[G57_MEMORY_PURGE] = 2, [G57_QUEUE_CREATE] = 1, [G57_SIGNAL] = 2, [G57_FREE] = 1, [G57_TIMELINE_EVENT] = 1};
    static const size_t BYTES[G57_CALLS] = {[G57_MEMORY_CREATE] = sizeof(struct g57_memory), [G57_MEMORY_SURFACE] = sizeof(struct g57_surface_memory), [G57_HEAP_CREATE] = sizeof(struct g57_heap),
                                            [G57_WAIT] = sizeof(struct g57_wait), [G57_MEMORY_IMPORT] = sizeof(struct g57_import)};
    static uint8_t junk[1 << 17];
    start();
    unsigned taken = 0, tried = 0;
    for (uint32_t call = 0; call < G57_CALLS + 4; call++)
        for (uint32_t scalars = 0; scalars <= 16; scalars++)
            for (unsigned k = 0; k < 9; k++) {
                const size_t bytes = (const size_t[]){0, 1, 15, 16, 23, 25, 4096, 4097, sizeof(junk)}[k];
                if (call < G57_CALLS && scalars == IN[call] && (bytes == BYTES[call] || call == G57_SUBMIT || call == G57_COUNTERS)) continue;
                const uint64_t in[16] = {0};
                tried++, taken += !IOConnectCallMethod(gpu, call, scalars ? in : NULL, scalars, bytes ? junk : NULL, bytes, NULL, NULL, NULL, NULL);
            }
    check(!taken, "%u calls with wrong numbers or sizes, %u were taken", tried, taken);

    uint32_t timeline, heap, state;
    const volatile uint64_t *value;
    const struct piece data = piece(PAGE, G57_DATA, G57_CACHED), combined = piece(PAGE, G57_DATA, G57_WRITE_COMBINED), tables = piece(PAGE, G57_TABLES, G57_CACHED), gone = piece(PAGE, G57_DATA, G57_CACHED);
    NEED(g57_timeline_create(gpu, &timeline, &value)), NEED(g57_heap_create(gpu, 1ull << 40, 2 << 20, &heap)), NEED(g57_free(gpu, gone.handle));
    const uint64_t WRONG[] = {0, 0xffffffff, 12345, gone.handle, 1ull << 32 | data.handle};
    for (unsigned i = 0; i < 5; i++) {
        const IOReturn r = g57_free(gpu, WRONG[i]);
        check(r == kIOReturnNotFound || (i == 4 && r == kIOReturnBadArgument), "free of %#llx: %#x", (unsigned long long)WRONG[i], (unsigned)r);
    }
    same("signal to memory", g57_signal(gpu, data.handle, 1), kIOReturnNotFound);
    same("signal to a queue", g57_signal(gpu, queue, 1), kIOReturnNotFound);
    same("purge a timeline", g57_memory_purge(gpu, timeline, G57_PURGE_ASK, &state), kIOReturnNotFound);
    same("purge to a fifth state", g57_memory_purge(gpu, data.handle, 4, &state), kIOReturnBadArgument);
    static const struct { const char *what; uint64_t address, bytes; } HEAP[] = {
        {"a heap of 1 MB", 2ull << 40, 1 << 20}, {"a heap beside 2 MB", (2ull << 40) + PAGE, 2 << 20}, {"a heap of 4 GB", 2ull << 40, 1ull << 32}, {"a heap of nothing", 2ull << 40, 0}, {"a heap on a heap", 1ull << 40, 2 << 20}};
    for (unsigned i = 0; i < 5; i++) same(HEAP[i].what, g57_heap_create(gpu, HEAP[i].address, HEAP[i].bytes, &state), kIOReturnBadArgument);
    struct g57_point p[2] = {{.timeline = timeline, .value = 0}, {.timeline = data.handle, .value = 0}};
    same("wait for memory", g57_wait_for(gpu, p, 2, false, 0), kIOReturnNotFound);
    same("wait for nothing", g57_wait_for(gpu, p, 0, true, 0), kIOReturnBadArgument);
    for (int i = 0; i < 3; i++) {
        struct g57_wait w = {.points = i == 0 ? G57_WAIT_POINTS + 1 : 1, .all = i == 1 ? 2 : 1, .point = {{.timeline = timeline, .kind = i == 2 ? 2 : 0}}};
        same((const char *[]){"wait for 65", "wait for more than all", "wait for a point of a third kind"}[i], IOConnectCallMethod(gpu, G57_WAIT, NULL, 0, &w, sizeof(w), NULL, NULL, NULL, NULL), kIOReturnBadArgument);
    }

    same("wait until a timeline is admitted", g57_wait_for(gpu, &(struct g57_point){timeline, G57_ADMITTED, 0}, 1, true, 0), kIOReturnNotFound);

    /* Submissions. Each starts from a good one with two items */
    const uint64_t chain_ = one(&combined, 0, combined.gpu + 4096, 1);
    uint64_t number, accepted = 0;
#define BROKEN(what, want, ...) do {                                                                                                               \
        struct g57_request *q = request(queue);                                                                                                    \
        item(q, compute(chain_)), item(q, pass_of(0, chain_, 0));                                                                                  \
        __VA_ARGS__;                                                                                                                               \
        const IOReturn r_ = g57_submit_request(gpu, q, &number);                                                                                   \
        accepted += !r_, same(what, r_, want);                                                                                                     \
    } while (0)
    BROKEN("another version", kIOReturnBadArgument, q->head.version = 1);
    BROKEN("a later version", kIOReturnBadArgument, q->head.version = 3);
    BROKEN("no queue", kIOReturnNotFound, q->head.queue = 0);
    BROKEN("memory as the queue", kIOReturnNotFound, q->head.queue = data.handle);
    BROKEN("a flag of the submission that nobody knows", kIOReturnBadArgument, q->head.flags = 2);
    BROKEN("an item of kind 0", kIOReturnBadArgument, q->item[1].kind = 0);
    BROKEN("an item of kind 3", kIOReturnBadArgument, q->item[1].kind = 3);
    BROKEN("an unknown flag", kIOReturnBadArgument, q->item[1].flags = 2);
    BROKEN("an item's zero", kIOReturnBadArgument, q->item[1].zero = 1);
    BROKEN("an item after itself", kIOReturnBadArgument, q->item[1].after = 2);
    BROKEN("an item after a later one", kIOReturnBadArgument, q->item[0].after = 2);
    BROKEN("a chain that is not aligned", kIOReturnBadArgument, q->item[0].first += 64);
    BROKEN("a chain below the lowest", kIOReturnBadArgument, q->item[0].first = 128);
    BROKEN("a chain at the end", kIOReturnBadArgument, q->item[0].first = G57_HIGHEST);
    BROKEN("compute without a chain", kIOReturnBadArgument, q->item[0].first = 0);
    BROKEN("compute with pixels", kIOReturnBadArgument, q->item[0].fragment = chain_);
    BROKEN("compute with a heap", kIOReturnBadArgument, q->item[0].heap = heap);
    BROKEN("a pass without pixels", kIOReturnBadArgument, q->item[1].fragment = 0);
    BROKEN("a pass with draws and no heap", kIOReturnBadArgument, q->item[1].first = chain_);
    BROKEN("a pass with a heap and no draws", kIOReturnBadArgument, q->item[1].heap = heap);
    BROKEN("memory as the heap", kIOReturnNotFound, q->item[1].first = chain_, q->item[1].heap = data.handle);
    BROKEN("waiting until something is admitted", kIOReturnBadArgument, waits(q, timeline, 0), q->wait[0].kind = G57_ADMITTED);
    BROKEN("signalling it", kIOReturnBadArgument, signals(q, timeline, 0), q->signal[0].kind = G57_ADMITTED);
    BROKEN("waiting for its own queue", kIOReturnBadArgument, waits(q, queue, 0));
    BROKEN("signal to a queue", kIOReturnNotFound, signals(q, queue, 1));
    BROKEN("signal to memory", kIOReturnNotFound, signals(q, data.handle, 1));
    BROKEN("a range without access", kIOReturnBadArgument, range(q, &data, 0, 0, 64));
    BROKEN("a range with more access", kIOReturnBadArgument, range(q, &data, 4, 0, 64));
    BROKEN("an empty range", kIOReturnBadArgument, range(q, &data, G57_READS, 0, 0));
    BROKEN("a range over the end", kIOReturnBadArgument, range(q, &data, G57_READS, 64, PAGE));
    BROKEN("a range over 2^64", kIOReturnBadArgument, range(q, &data, G57_READS, ~63ull, 128));
    BROKEN("a range of write-combined memory", kIOReturnBadArgument, range(q, &combined, G57_READS, 0, 64));
    BROKEN("writing tables", kIOReturnNotPrivileged, range(q, &tables, G57_WRITES, 0, 64));
    BROKEN("a range of a heap", kIOReturnNotFound, range(q, &(struct piece){.handle = heap}, G57_READS, 0, 64));
    BROKEN("memory as a surface", kIOReturnBadArgument, q->head.surfaces = 1, q->surface[0] = (struct g57_surface){data.handle, G57_READS});
    check(!accepted, "%llu of them were taken", (unsigned long long)accepted);

    static uint8_t bytes[sizeof(struct g57_request) + 64];
    struct g57_request *q = request(queue);
    item(q, compute(chain_));
    const size_t size = g57_pack(q, bytes);
    for (size_t n = 0; n <= sizeof(bytes); n += n < size + 64 ? 1 : 4099) if (n != size) accepted += !g57_submit_bytes(gpu, bytes, n, &number);
    check(!accepted, "one item in every other size: %llu were taken", (unsigned long long)accepted);
    static const size_t COUNT[] = {offsetof(struct g57_submit, items), offsetof(struct g57_submit, waits), offsetof(struct g57_submit, signals), offsetof(struct g57_submit, surfaces), offsetof(struct g57_submit, ranges)};
    for (int i = 0; i < 5; i++) for (int k = 0; k < 4; k++) {
        g57_pack(q, bytes), memcpy(bytes + COUNT[i], &(const uint32_t[]){1025, 0x08000001, 0x80000000, ~0u}[k], 4);
        accepted += !g57_submit_bytes(gpu, bytes, size, &number) + !g57_submit_bytes(gpu, bytes, sizeof(struct g57_request), &number);
    }
    check(!accepted, "counts that are too large: %llu were taken", (unsigned long long)accepted);

    /* One bit changed anywhere. What is taken may fault, and may wait for ever, so its queue goes after some */
    const unsigned TIMES = 5000 * rounds;
    uint32_t other = 0;
    const volatile struct g57_queue_page *other_page;
    for (unsigned n = 0; n < TIMES; n++) {
        if (n % 50 == 0) {
            if (other) NEED(g57_free(gpu, other));
            NEED(queue_later(&other, &other_page));
        }
        q = request(other);
        item(q, compute(chain_)), item(q, pass_of(chain_, chain_, heap))->after = 1, waits(q, timeline, 0), signals(q, timeline, 1), range(q, &data, G57_READS, 128, 256);
        const size_t all = g57_pack(q, bytes);
        bytes[dice() % all] ^= 1u << dice() % 8;
        accepted += !g57_submit_bytes(gpu, bytes, all, &number);
    }
    NEED(g57_free(gpu, other));
    say("info", "%u submissions with one wrong bit, %llu were taken", TIMES, (unsigned long long)accepted);
    check(works(), "a good job still works");
}

static void t_rights(void) {
    io_connect_t c;
    struct g57_counters n;
    uint32_t handle;
    const volatile struct g57_queue_page *p;
    const volatile uint64_t *value;
    start();
    const bool root = !geteuid();
    IOReturn r = g57_open(G57_DISPLAY, &c);
    if (r) same("the window server's connection, without its right", r, kIOReturnNotPrivileged);
    else check(root, "the window server's connection was given to user %d", (int)geteuid()), (void)IOServiceClose(c);
    r = g57_open(G57_MEASURE, &c);
    same(root ? "root may look at the counters" : "only root may look at the counters", r, root ? 0 : kIOReturnNotPrivileged);
    if (!r) {
        same("but that connection makes no queue", g57_queue_create(c, G57_NORMAL, &handle, &p), kIOReturnNotPrivileged);
        same("and no timeline", g57_timeline_create(c, &handle, &value), kIOReturnNotPrivileged), (void)IOServiceClose(c);
    }
    unsigned given = 0;
    for (uint32_t type = 0; type < 64; type++) given += !g57_open(type, &c);
    for (int i = 0; i < 4; i++) given += !g57_open((const uint32_t[]){G57_DRAW - 1, G57_MEASURE + 1, 0x80000000, ~0u}[i], &c);
    check(!given, "the connections that macOS's own libraries try, and other types: %u of 68 were given", given);
    same("counters on a connection for drawing", g57_counters_of(gpu, &n), kIOReturnNotPrivileged);
    same("the highest priority for everybody", g57_queue_create(gpu, G57_HIGHEST_PRIORITY, &handle, &p), kIOReturnNotPrivileged);
    same("a fourth priority", g57_queue_create(gpu, 3, &handle, &p), kIOReturnBadArgument);
    NEED(g57_open(G57_DRAW, &c));
    const struct piece mine = piece(PAGE, G57_DATA, G57_CACHED);
    bool found = false;
    for (uint32_t h = mine.handle & 0xffff; h < 64; h++) for (uint32_t g = 1; g < 4; g++) found |= !g57_free(c, g << 16 | h);
    check(!found, "another connection finds none of this one's objects");
    for (int i = 0; i < 2; i++) { /* in another process, since it must die of it */
        const int status = ended(spawn("=writes", i ? "timeline" : "queue", NULL));
        check(WIFSIGNALED(status) && (WTERMSIG(status) == SIGBUS || WTERMSIG(status) == SIGSEGV), "a program that writes into its %s's page dies: %#x", i ? "timeline" : "queue", status);
    }
}
static void r_writes(const char *what) {
    uint32_t handle;
    const volatile uint64_t *value = NULL;
    start(), NEED(g57_timeline_create(gpu, &handle, &value));
    *(volatile uint64_t *)(uintptr_t)(*what == 't' ? value : &page->finished) = 7;
}

static void t_limits(void) {
    struct g57_info info;
    io_connect_t c[16];
    unsigned n = 0;
    IOReturn r;
    start(), NEED(g57_info_of(gpu, &info));
    while (n < 16 && !(r = g57_open(G57_DRAW, &c[n]))) n++;
    check(n == 7 && r == G57_NO_RESOURCES, "%u more connections, then %#x", n, (unsigned)r);
    while (n) NEED(IOServiceClose(c[--n]));
    same("and again after they are closed", g57_open(G57_DRAW, &c[0]), 0);
    NEED(IOServiceClose(c[0]));

    static uint32_t handle[4096];
    static const volatile uint64_t *value[4096];
    const volatile struct g57_queue_page *p[256];
    while (n < 4096 && !(r = g57_timeline_create(gpu, &handle[n], &value[n]))) n++;
    check(n == 2048 && r == G57_NO_RESOURCES, "%u timelines, then %#x", n, (unsigned)r);
    bool apart = true;
    for (unsigned i = 0; i < n; i++) NEED(g57_signal(gpu, handle[i], i + 1));
    for (unsigned i = 0; i < n; i++) apart &= *value[i] == i + 1;
    check(apart, "each has its own value");
    while (n > 1) NEED(g57_free(gpu, handle[--n])); /* one stays */
    uint32_t queues[256];
    unsigned k = 0;
    while (k < 256 && !(r = g57_queue_create(gpu, G57_NORMAL, &queues[k], &p[k]))) k++;
    check(k == 63 && r == G57_NO_RESOURCES, "%u more queues, then %#x", k, (unsigned)r);

    /* Submissions that wait for a value that comes later */
    uint64_t number, all = 0;
    for (unsigned i = 0; i <= k; i++) { /* the last one is the queue that was there before */
        unsigned one_ = 0;
        struct g57_request *q = request(i < k ? queues[i] : queue);
        waits(q, handle[0], 1000);
        while (one_ < 300 && !(r = g57_submit_request(gpu, q, &number))) one_++;
        all += one_;
        if (!i) check(one_ == G57_UNFINISHED && r == G57_NO_RESOURCES, "%u unfinished submissions in a queue, then %#x", one_, (unsigned)r);
    }
    check(all == G57_UNFINISHED_ALL && r == G57_NO_RESOURCES, "%llu in a program, then %#x", (unsigned long long)all, (unsigned)r);
    NEED(g57_signal(gpu, handle[0], 1000));
    for (unsigned i = 0; i <= k; i++) NEED(wait_queue(i < k ? queues[i] : queue, G57_UNFINISHED, 2000));
    check(works(), "then they end, and the next one is taken");
    while (k) NEED(g57_free(gpu, queues[--k]));

    struct g57_memory_made made;
    same("a piece larger than the largest", g57_memory_create(gpu, 1ull << 45, info.largest_memory + PAGE, 0, G57_NO_CPU, &made), G57_NO_RESOURCES);
    enum { EACH = 64 << 20 };
    uint32_t pieces[1024];
    for (n = 0; n < 1024 && !(r = g57_memory_create(gpu, (1ull << 45) + n * ((uint64_t)EACH + PAGE), EACH, 0, G57_NO_CPU, &made)); n++) pieces[n] = made.handle;
    check(r == G57_NO_RESOURCES && n * (uint64_t)EACH <= info.memory_limit && (n + 2) * (uint64_t)EACH > info.memory_limit, "%u MB of memory, then %#x; the limit is %llu MB", n * (EACH >> 20), (unsigned)r,
          (unsigned long long)info.memory_limit >> 20);
    check(works(), "jobs work with all memory taken");
    while (n) NEED(g57_free(gpu, pieces[--n]));
    const uint64_t freed = now_us(); /* the GPU still has to forget it: the driver waits for that, and not the program */
    same("memory again as soon as it is freed", g57_memory_create(gpu, 1ull << 46, EACH, 0, G57_NO_CPU, &made), 0);
    say("info", "after %llu us", (unsigned long long)(now_us() - freed));
}

static void t_purge(void) {
    uint32_t before;
    start();
    const struct piece p = piece(4 * PAGE, G57_DATA, G57_CACHED), jobs = piece(PAGE, G57_DATA, G57_WRITE_COMBINED);
    for (uint64_t i = 0; i < p.bytes / 8; i++) *cell(&p, i) = i + 1;
#define PURGE(state, was, text) do { NEED(g57_memory_purge(gpu, p.handle, state, &before)); check(before == (was), "%s: was %u", text, before); } while (0)
    PURGE(G57_PURGE_ASK, G57_PURGE_KEEP, "new memory is kept");
    PURGE(G57_PURGE_VOLATILE, G57_PURGE_KEEP, "volatile");
    struct g57_request *q = request(queue);
    item(q, compute(one(&jobs, 0, p.gpu, 77))), range(q, &p, G57_WRITES, 0, 64);
    const struct g57_record r = run(q);
    check(r.result == G57_PAGE_FAULT || !r.result, "the GPU can't reach it then, or not for long: %s", g57_result_name(r.result));
    NEED(g57_memory_purge(gpu, p.handle, G57_PURGE_KEEP, &before));
    bool right = true;
    for (uint64_t i = 0; i < p.bytes / 8; i++) right &= *cell(&p, i) == (before == G57_PURGE_EMPTY ? 0 : !i && !r.result ? 77 : i + 1);
    check((before == G57_PURGE_VOLATILE || before == G57_PURGE_EMPTY) && right, "kept again: was %u, and the content is %s", before, before == G57_PURGE_EMPTY ? "gone, as it says" : "still there");
    PURGE(G57_PURGE_EMPTY, G57_PURGE_KEEP, "emptied");
    PURGE(G57_PURGE_KEEP, G57_PURGE_EMPTY, "kept again");
    q = request(queue), item(q, compute(one(&jobs, 0, p.gpu + 8, 78))), range(q, &p, G57_WRITES, 0, 64);
    check(!run(q).result && *cell(&p, 1) == 78, "the GPU writes into it again");
}

/* Two threads free the same handle: one of them has freed it. And one frees what a job of the other is about to use */
static uint32_t victim;
static _Atomic unsigned go_, ready_, freed_, refused_;
static void *frees(void *unused) {
    (void)unused;
    for (unsigned n = 1;; n++) {
        ready_++;
        while (go_ < n) {}
        if (!victim) return NULL;
        const IOReturn r = g57_free(gpu, victim);
        if (!r) freed_++;
        else if (r == kIOReturnNotFound) refused_++;
    }
}
static void t_race(void) {
    const unsigned TIMES = 2000 * rounds;
    pthread_t t[2];
    start();
    for (int i = 0; i < 2; i++) pthread_create(&t[i], NULL, frees, NULL);
    for (unsigned n = 1; n <= TIMES + 1; n++) {
        while (ready_ < 2 * n) {}
        victim = n <= TIMES ? piece(PAGE, G57_DATA, G57_CACHED).handle : 0, go_ = n;
    }
    for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
    check(freed_ == TIMES && refused_ == TIMES, "%u handles freed by two threads at once: %u times freed, %u times not found", TIMES, (unsigned)freed_, (unsigned)refused_);
    const struct piece jobs = piece(64 * JOB, G57_DATA, G57_WRITE_COMBINED);
    unsigned done = 0, faults = 0, other = 0;
    for (unsigned n = 0; n < TIMES / 4; n++) { /* freed right after the submission: what was mapped then stays until the job is done */
        const struct piece p = piece(PAGE, G57_DATA, G57_CACHED);
        struct g57_request *q = request(queue);
        item(q, compute(chain(&jobs, 0, 64, p.gpu, 8, n)));
        const uint64_t number = submit(q);
        NEED(g57_free(gpu, p.handle));
        const uint32_t result = finish(queue, page, number).result;
        done += result == G57_OK, faults += result == G57_PAGE_FAULT, other += result != G57_OK && result != G57_PAGE_FAULT;
    }
    check(done == TIMES / 4, "memory freed behind a submission that uses it: %u good, %u page faults, %u others", done, faults, other);
    check(works(), "a good job still works");
}

/* Opens, leaves work behind and closes, all the time. A program has no more than 8 at once, and closed ones must not get in its way */
static void *opens(void *arg) {
    unsigned *const n = arg;
    for (unsigned i = 0; i < 500 * rounds; i++) {
        io_connect_t c;
        uint32_t q_;
        const volatile struct g57_queue_page *page_;
        struct g57_memory_made made;
        if (g57_open(G57_DRAW, &c)) continue;
        bool good = !g57_queue_create(c, G57_NORMAL, &q_, &page_) && !g57_memory_create(c, 1ull << 33, 16 * PAGE, G57_DATA, G57_WRITE_COMBINED, &made);
        const struct piece p = {1ull << 33, 16 * PAGE, (uint8_t *)(uintptr_t)made.cpu, made.handle};
        if (good) {
            struct { struct g57_submit head; struct g57_item item; } s = {{.version = G57_VERSION, .queue = q_, .items = 1}, compute(chain(&p, 0, 2000, p.gpu + 15 * PAGE, 0, i))};
            uint64_t number;
            for (int k = 0; k < 4; k++) good &= !g57_submit_bytes(c, &s, sizeof(s), &number);
        }
        *n += good && !IOServiceClose(c);
    }
    return NULL;
}
static void t_opens(void) {
    struct g57_counters before = {0};
    unsigned right[2] = {0};
    pthread_t t[2];
    const bool root = counters(&before);
    const uint64_t began = now_us();
    opens(&right[0]), opens(&right[0]);
    check(right[0] == 1000 * rounds, "%u of %u times a connection opens while closed ones still work, %.0f us each", right[0], 1000 * rounds, (double)(now_us() - began) / (1000 * rounds));
    right[0] = 0;
    for (int i = 0; i < 2; i++) pthread_create(&t[i], NULL, opens, &right[i]);
    for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
    check(right[0] + right[1] == 1000 * rounds, "%u of %u by two threads at once", right[0] + right[1], 1000 * rounds);
    io_connect_t c[9];
    unsigned n = 0;
    const uint64_t at = now_us();
    while (n < 9 && !g57_open(G57_DRAW, &c[n])) n++;
    check(n == 8 && now_us() - at < 1000000, "but only %u that are open, and the next is refused at once", n);
    while (n) NEED(IOServiceClose(c[--n]));
    if (root) nothing_left(&before, "that");
    start(), check(works(), "a good job still works");
}

static void t_connections(void) {
    struct g57_counters before = {0};
    const bool root = counters(&before);
    const unsigned TIMES = 10000 * rounds;
    const uint64_t began = now_us();
    for (unsigned n = 0; n < TIMES; n++) {
        NEED(g57_open(G57_DRAW, &gpu));
        if (n % 4 == 0) { /* some leave everything behind */
            uint32_t handle;
            const volatile uint64_t *value;
            const struct piece p = piece(2 * PAGE, G57_DATA, n % 8 ? G57_CACHED : G57_WRITE_COMBINED);
            NEED(g57_timeline_create(gpu, &handle, &value)), NEED(g57_queue_create(gpu, G57_NORMAL, &queue, &page));
            NEED(g57_heap_create(gpu, 1ull << 41, 4 << 20, &handle));
            struct g57_request *q = request(queue);
            item(q, compute(one(&p, 0, p.gpu + PAGE, n))), (void)submit(q);
        }
        NEED(IOServiceClose(gpu));
    }
    check(true, "%u connections opened and closed, %.0f us each", TIMES, (double)(now_us() - began) / TIMES);
    if (root) nothing_left(&before, "that");
    start(), check(works(), "a good job still works");
}

/* ---- jobs ---- */

static void t_jobs(void) {
    static const char *const CPU[] = {"", "cached", "write-combined"};
    uint32_t heap;
    start(), NEED(g57_heap_create(gpu, 1ull << 41, 2 << 20, &heap));
    for (uint32_t cpu = G57_CACHED; cpu <= G57_WRITE_COMBINED; cpu++) {
        enum { FLIGHT = 32 };
        const unsigned TIMES = 1024 * rounds;
        const struct piece p = piece(2 * PAGE, G57_DATA, cpu);
        unsigned right = 0, order = 0;
        uint64_t number[FLIGHT], last_end = 0, began = now_us();
        for (unsigned n = 0; n < TIMES; n += FLIGHT) { /* alone, or 32 on their way at the same time */
            const bool alone = n / FLIGHT % 2;
            uint64_t want[FLIGHT][2];
            for (unsigned i = 0; i < FLIGHT; i++) {
                struct g57_request *q = request(queue);
                const uint64_t to = p.gpu + PAGE + 64 * i;
                const int kind = (n + i) % 3; /* compute, only pixels, both */
                *cell(&p, (PAGE + 64 * i) / 8) = *cell(&p, (PAGE + 64 * i) / 8 + 1) = 0;
                want[i][0] = kind != 1 ? n + i + 1 : 0, want[i][1] = kind ? ~(uint64_t)n : 0;
                const uint64_t first = one(&p, 2 * i, to, want[i][0]), fragment = one(&p, 2 * i + 1, to + 8, want[i][1]);
                item(q, kind == 0 ? compute(first) : pass_of(kind == 2 ? first : 0, fragment, kind == 2 ? heap : 0));
                if (cpu == G57_CACHED) range(q, &p, G57_READS | G57_WRITES, 2 * JOB * i, 2 * JOB), range(q, &p, G57_WRITES, PAGE + 64 * i, 64);
                number[i] = submit(q);
                if (alone) NEED(wait_queue(queue, number[i], 10000));
            }
            NEED(wait_queue(queue, number[FLIGHT - 1], 10000));
            for (unsigned i = 0; i < FLIGHT; i++) {
                const struct g57_record r = g57_record_of(page, number[i]);
                right += !r.result && r.number == number[i] && *cell(&p, (PAGE + 64 * i) / 8) == want[i][0] && *cell(&p, (PAGE + 64 * i) / 8 + 1) == want[i][1];
                order += r.gpu_start && r.gpu_end >= r.gpu_start && (!alone || r.gpu_start >= last_end), last_end = MAX(last_end, r.gpu_end); /* the GPU does two things at once */
            }
        }
        check(right == TIMES, "%u of %u jobs and passes right, %s memory, %.0f us each", right, TIMES, CPU[cpu], (double)(now_us() - began) / TIMES);
        check(order == TIMES && page->finished == number[FLIGHT - 1], "their times make sense (%u), and the queue says that %llu have ended", order, (unsigned long long)page->finished);
    }
    static const struct { const char *what; uint64_t at; } PLACE[] = {{"at the lowest address", G57_LOWEST}, {"below 4 GB", (1ull << 32) - 2 * PAGE}, {"at 4 GB", 1ull << 32}, {"at 2^39", 1ull << 39},
                                                                      {"above 2^40", (1ull << 40) + (1ull << 33)}, {"in the last page that data can have", G57_HIGHEST - 2 * PAGE}};
    for (unsigned i = 0; i < sizeof(PLACE) / sizeof(*PLACE); i++) {
        if (PLACE[i].at == 1ull << 32) { io_connect_t again; NEED(g57_open(G57_DRAW, &again)), gpu = again, NEED(g57_queue_create(gpu, G57_NORMAL, &queue, &page)); } /* the other has it in use */
        const struct piece p = piece_at(gpu, PLACE[i].at, PAGE, G57_DATA, G57_WRITE_COMBINED);
        const struct g57_record r = run_item(compute(one(&p, 126, p.gpu + PAGE - 8 - JOB, 42 + i)));
        check(!r.result && *cell(&p, (PAGE - 8 - JOB) / 8) == 42 + i, "job and value %s: %s", PLACE[i].what, g57_result_name(r.result));
    }
}

static void t_order(void) {
    uint32_t timeline, second, heap;
    const volatile uint64_t *value;
    const volatile struct g57_queue_page *second_page;
    start(), NEED(g57_timeline_create(gpu, &timeline, &value)), NEED(g57_queue_create(gpu, G57_BACKGROUND, &second, &second_page)), NEED(g57_heap_create(gpu, 1ull << 41, 2 << 20, &heap));
    const struct piece p = piece(64 * 300 * JOB + PAGE, G57_DATA, G57_WRITE_COMBINED);
    const uint64_t out = p.gpu + 64 * 300 * JOB;
    volatile uint64_t *const o = cell(&p, 64 * 300 * JOB / 8);
    /* The last one writes last. Long chains in front, so that a wrong order shows */
    unsigned right = 0;
    for (unsigned n = 0; n < 50 * rounds; n++) {
        struct g57_request *q = request(queue);
        for (unsigned i = 0; i < G57_ITEMS; i++) {
            const uint64_t c = chain(&p, 300 * i, i % 3 ? 1 : 200, out, 0, 1000 * i);
            item(q, i % 4 == 3 ? pass_of(0, c, 0) : compute(c))->after = i ? 1ull << (i - 1) : 0;
        }
        right += !run(q).result && *o == 1000 * 63 + 199;
    }
    check(right == 50 * rounds, "%u of %u times 64 items each after the one before", right, 50 * rounds);
    right = 0;
    for (unsigned n = 0; n < 50 * rounds; n++) right += !run_item(pass_of(chain(&p, 0, 200, out, 0, 1), one(&p, 300, out, 5000), heap)).result && *o == 5000;
    check(right == 50 * rounds, "%u of %u times the pixels after the vertices", right, 50 * rounds);
    right = 0;
    for (unsigned n = 0; n < 50 * rounds; n++) {
        uint64_t number = 0;
        for (unsigned i = 0; i < 32; i++) {
            struct g57_request *q = request(queue);
            item(q, compute(chain(&p, 300 * i, i % 3 ? 1 : 200, out, 0, 1000 * i)))->flags = G57_AFTER_EARLIER, number = submit(q);
        }
        const struct g57_record r = finish(queue, page, number);
        right += !r.result && *o == 1000 * 31;
    }
    check(right == 50 * rounds, "%u of %u times 32 submissions, each after all earlier ones", right, 50 * rounds);
    /* Two queues that take turns by the timeline. Submitted in the wrong order */
    uint64_t a[16], b[16], t = 0, longest = 0;
    right = 0;
    for (unsigned n = 0; n < 20 * rounds; n++, t += 32) {
        for (int mine = 0; mine < 2; mine++) for (unsigned i = 0; i < 16; i++) {
            struct g57_request *q = request(mine ? queue : second);
            const unsigned step = 2 * i + !mine;
            waits(q, timeline, t + step), signals(q, timeline, t + step + 1);
            item(q, compute(chain(&p, 300 * step, 20, out, 0, 1000 * step))), (mine ? a : b)[i] = submit(q);
        }
        const uint64_t began = now_us();
        NEED(g57_wait_for(gpu, &(struct g57_point){.timeline = timeline, .value = t + 32}, 1, true, 90000000)); /* the second queue is in the background: with other programs each of its turns may take half a second */
        if (now_us() - began > longest) longest = now_us() - began;
        uint64_t last = 0;
        bool good = *o == 31019 && *value == t + 32;
        for (unsigned i = 0; i < 16; i++) {
            const struct g57_record x = g57_record_of(page, a[i]), y = finish(second, second_page, b[i]);
            good &= !x.result && !y.result && x.gpu_start >= last && y.gpu_start >= x.gpu_end, last = y.gpu_end;
        }
        right += good;
    }
    check(right == 20 * rounds, "%u of %u times 32 turns of two queues by one timeline, the longest took %.1f ms", right, 20 * rounds, longest / 1000.0);
}

struct sleeper { uint32_t timeline; uint64_t value, took; IOReturn result; io_connect_t connection; };
static void *sleeps(void *arg) {
    struct sleeper *const s = arg;
    const uint64_t began = now_us();
    s->result = g57_wait_for(s->connection, &(struct g57_point){.timeline = s->timeline, .value = s->value}, 1, true, 5000000);
    return s->took = now_us() - began, NULL;
}
static void t_points(void) {
    uint32_t t[3];
    const volatile uint64_t *v[3];
    start();
    for (int i = 0; i < 3; i++) NEED(g57_timeline_create(gpu, &t[i], &v[i])), check(!*v[i], "a new timeline is at 0");
    NEED(g57_signal(gpu, t[0], 10)), NEED(g57_signal(gpu, t[0], 5));
    check(*v[0] == 10, "it never goes back: %llu", (unsigned long long)*v[0]);
    struct g57_point p[3] = {{.timeline = t[0], .value = 10}, {.timeline = t[1], .value = 1}, {.timeline = queue, .value = 0}};
    same("any of three", g57_wait_for(gpu, p, 3, false, 0), 0), same("all of three, without time", g57_wait_for(gpu, p, 3, true, 0), kIOReturnTimeout);
    uint64_t began = now_us();
    same("all of three, 50 ms", g57_wait_for(gpu, p, 3, true, 50000), kIOReturnTimeout);
    const uint64_t slept = now_us() - began;
    check(slept >= 50000 && slept < 80000, "that took %.1f ms", slept / 1000.0);

    struct sleeper s[4];
    pthread_t thread[4];
    for (int i = 0; i < 4; i++) s[i] = (struct sleeper){t[1], i < 3 ? 1 : 2, .connection = gpu}, pthread_create(&thread[i], NULL, sleeps, &s[i]);
    usleep(20000), NEED(g57_signal(gpu, t[1], 1));
    for (int i = 0; i < 3; i++) pthread_join(thread[i], NULL);
    check(!s[0].result && !s[1].result && !s[2].result && *v[1] == 1, "three threads wake up, after %.1f ms", s[0].took / 1000.0);
    NEED(g57_signal(gpu, t[1], 2)), pthread_join(thread[3], NULL);
    same("the fourth with the next value", s[3].result, 0);

    /* Signals come in every case: with no work, and from work that fails */
    struct g57_request *q = request(queue);
    waits(q, t[2], 1), signals(q, t[2], 2);
    const uint64_t number = submit(q);
    usleep(10000), check(page->finished < number && *v[2] == 0, "a submission without items waits as well");
    NEED(g57_signal(gpu, t[2], 1)), same("and then signals", g57_wait_for(gpu, &(struct g57_point){.timeline = t[2], .value = 2}, 1, true, 1000000), 0);
    const struct piece jobs = piece(PAGE, G57_DATA, G57_WRITE_COMBINED);
    q = request(queue), item(q, compute(one(&jobs, 0, jobs.gpu + jobs.bytes, 1))), signals(q, t[2], 3);
    const struct g57_record r = run(q);
    check(r.result == G57_PAGE_FAULT && *v[2] == 3, "one that fails (%s) signals, too", g57_result_name(r.result));

    /* What nobody will ever signal goes with its queue, its timeline, or its connection */
    uint32_t stuck;
    const volatile struct g57_queue_page *stuck_page;
    NEED(g57_queue_create(gpu, G57_NORMAL, &stuck, &stuck_page));
    q = request(stuck), waits(q, t[2], 1000), signals(q, t[2], 4), (void)submit(q);
    NEED(g57_free(gpu, stuck)), same("a freed queue gives up what waits", g57_wait_for(gpu, &(struct g57_point){.timeline = t[2], .value = 4}, 1, true, 1000000), 0);
    io_connect_t other;
    uint32_t theirs;
    const volatile uint64_t *their_value;
    NEED(g57_open(G57_DRAW, &other)), NEED(g57_timeline_create(other, &theirs, &their_value));
    s[0] = (struct sleeper){theirs, 1, .connection = other}, pthread_create(&thread[0], NULL, sleeps, &s[0]);
    usleep(20000), NEED(IOServiceClose(other)), pthread_join(thread[0], NULL);
    check(s[0].result && s[0].took < 1000000, "closing a connection wakes who waits there: %#x after %.1f ms", (unsigned)s[0].result, s[0].took / 1000.0);
    check(works(), "a good job still works");
}

/* Cached memory, of which the kernel only knows what the submission says. The CPU has written into the lines beside it right before */
static unsigned stale(const struct piece *p, unsigned times, bool say_so) {
    unsigned wrong = 0;
    for (unsigned n = 0; n < times; n++) {
        enum { MOST = 24 };
        const unsigned jobs = 1 + dice() % MOST, at = dice() % (512 - MOST); /* somewhere in a ring of jobs */
        const uint64_t line = 1024 + dice() % 900, seed = (uint64_t)dice() << 32 | n;
        volatile uint64_t *const o = cell(p, line * 8);
        for (int i = 0; i < 8; i++) o[i - 8] = ~seed, o[8 * (int)jobs + i] = ~seed; /* neighbours */
        for (unsigned i = 0; i < 8 * jobs; i++) o[i] = ~0ull - i;
        struct g57_request *q = request(queue);
        item(q, compute(chain(p, at, jobs, p->gpu + 64 * line, 64, seed)));
        if (say_so) range(q, p, G57_READS | G57_WRITES, at * JOB, jobs * JOB), range(q, p, G57_WRITES, 64 * line, 64 * jobs - 56); /* the last one ends after 8 bytes */
        bool good = !run(q).result;
        for (unsigned i = 0; i < 8 * jobs; i++) good &= o[i] == (i % 8 ? ~0ull - i : seed + i / 8);
        for (int i = 0; i < 8; i++) good &= o[i - 8] == ~seed && o[8 * (int)jobs + i] == ~seed;
        wrong += !good;
    }
    return wrong;
}
static void t_caches(void) {
    start();
    const struct piece p = piece(8 * PAGE, G57_DATA, G57_CACHED);
    const unsigned wrong = stale(&p, 1000 * rounds, true);
    check(!wrong, "%u rounds in cached memory: %u with old or lost bytes", 1000 * rounds, wrong);
    say("info", "without naming the ranges %u of 200 go wrong. With 0 the test above would say nothing", stale(&p, 200, false));
}

static void t_heap(void) {
    enum { PIECE = 2 << 20, PIECES = 8 };
    const uint64_t at = 1ull << 41;
    uint32_t heap;
    struct g57_counters a = {0}, z = {0};
    start(), NEED(g57_heap_create(gpu, at, PIECES * PIECE, &heap));
    const struct piece p = piece(4 * PAGE, G57_DATA, G57_WRITE_COMBINED);
    const uint64_t out = p.gpu + 3 * PAGE;
    const bool root = counters(&a);
    for (int again = 0; again < 2; again++) {
        const struct g57_record r = run_item(pass_of(chain(&p, 0, PIECES, at + 4096, PIECE, 1), one(&p, 20, out, 7 + again), heap));
        check(!r.result && *cell(&p, 3 * PAGE / 8) == (uint64_t)(7 + again), "a pass that writes into all %d pieces of its heap%s: %s, %llu us", PIECES, again ? " once more" : "", g57_result_name(r.result), (unsigned long long)(r.gpu_end - r.gpu_start));
    }
    if (root) NEED(!counters(&z)), check(z.pieces - a.pieces == PIECES, "%llu pieces came", (unsigned long long)(z.pieces - a.pieces));
    struct g57_record r = run_item(pass_of(one(&p, 0, at + PIECES * PIECE, 1), one(&p, 20, out, 9), heap));
    check(r.result == G57_PAGE_FAULT && *cell(&p, 3 * PAGE / 8) == 8, "one byte further there is nothing (%s), and the pixels aren't shaded", g57_result_name(r.result));
    uint32_t second;
    NEED(g57_heap_create(gpu, 2 * at, PIECE, &second));
    r = run_item(compute(one(&p, 0, 2 * at, 1)));
    check(r.result == G57_PAGE_FAULT, "a heap only fills for the pass that has it: %s", g57_result_name(r.result));
    uint64_t number[32];
    unsigned right = 0;
    for (unsigned i = 0; i < 32; i++) {
        struct g57_request *q = request(queue);
        item(q, pass_of(one(&p, 2 * i, at + 8 * i, i), one(&p, 2 * i + 1, out + 8 * i, i), heap)), number[i] = submit(q);
    }
    NEED(g57_free(gpu, heap));
    for (unsigned i = 0; i < 32; i++) right += !finish(queue, page, number[i]).result && *cell(&p, 3 * PAGE / 8 + i) == i;
    check(right == 32, "%u of 32 passes with one heap, which is freed behind them", right);
}

/* ---- what Metal needs beside jobs ---- */

/* A page of zeros belongs to each piece of data, for reading. As the start of a chain, zeros are a job of no kind. The GPU also writes into jobs, so that can
 * end in two ways. But where nothing is, it ends in a third */
static bool nothing_at(uint64_t address) {
    struct g57_request *q = request(queue);
    item(q, compute(address));
    const struct g57_record r = run(q);
    return r.result == G57_PAGE_FAULT && (r.status & 0xf8) == 0xc0;
}
static void t_behind(void) {
    struct g57_memory_made made;
    start();
    const struct piece jobs = piece(64 * JOB, G57_DATA, G57_WRITE_COMBINED), p[2] = {piece(3 * PAGE, G57_DATA, G57_CACHED), piece(PAGE, G57_DATA, G57_NO_CPU)}, table = piece(PAGE, G57_TABLES, G57_WRITE_COMBINED);
    for (int i = 0; i < 2; i++) {
        const uint64_t end = p[i].gpu + p[i].bytes;
        const bool reads = !nothing_at(end), further = !nothing_at(end + PAGE);
        struct g57_request *q = request(queue);
        item(q, compute(one(&jobs, 0, end, 1)));
        const uint32_t writes = run(q).result;
        const bool again = !nothing_at(end);
        check(reads && again && !further && writes == G57_PAGE_FAULT, "%s: behind it zeros can be read (%d, %d), not written (%s), and one page further there is nothing (%d)",
              (const char *const[]){"memory", "memory without the CPU"}[i], reads, again, g57_result_name(writes), further);
        check(g57_memory_create(gpu, end, PAGE, G57_DATA, G57_CACHED, &made) != kIOReturnSuccess, "nothing else can have that address");
    }
    check(nothing_at(table.gpu + table.bytes), "behind tables there is nothing");
    struct g57_request *q;
    for (int i = 0; i < 2; i++) NEED(g57_free(gpu, p[i].handle));
    q = request(queue), item(q, compute(one(&jobs, 0, jobs.gpu + 4096, 5)));
    check(run(q).result == G57_OK && *cell(&jobs, 512) == 5, "and the GPU goes on");
}

static void *own_pages(uint64_t bytes) { /* of this program, at a multiple of G57_PAGE */
    uint8_t *const at = mmap(NULL, bytes + PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (at == MAP_FAILED) exit(1);
    return at + (-(uintptr_t)at & (PAGE - 1));
}
static void t_import(void) {
    enum { PAGES = 8 }; /* as many as stale() wants */
    struct g57_memory_made made;
    start();
    const struct piece jobs = piece(PAGE, G57_DATA, G57_WRITE_COMBINED);
    uint8_t *const mine = own_pages(PAGES * PAGE), *const other = own_pages(2 * PAGE);
    volatile uint64_t *const o = (volatile uint64_t *)mine;
    for (uint64_t i = 0; i < PAGES * PAGE / 8; i++) o[i] = i;
    uint64_t at = fresh(PAGES * PAGE);
    NEED(g57_memory_import(gpu, at, mine, PAGES * PAGE, true, &made));
    const struct piece p = {at, made.bytes, mine, made.handle};
    bool kept = made.cpu == (uintptr_t)mine && made.bytes == PAGES * PAGE;
    for (uint64_t i = 0; i < PAGES * PAGE / 8; i++) kept &= o[i] == i;
    check(kept, "the program's pages stay where they are, with what is in them");
    unsigned wrong = stale(&p, 200 * rounds, true); /* it takes the jobs from there, too */
    check(!wrong, "the GPU reads and writes them: %u of %u rounds wrong", wrong, 200 * rounds);
    uint32_t state;
    NEED(g57_memory_purge(gpu, p.handle, G57_PURGE_ASK, &state)), check(state == G57_PURGE_KEEP, "nobody takes them: state %u", state);
    same("the driver doesn't either", g57_memory_purge(gpu, p.handle, G57_PURGE_VOLATILE, &state), kIOReturnNotPrivileged);

    /* The GPU reads only, by the program's wish or since the program itself can't write there */
    strcpy((char *)other, "nobody changes this");
    for (int k = 0; k < 2; k++) {
        if (k && mprotect(other, 2 * PAGE, PROT_READ)) exit(1);
        if (k) same("pages that the program can't write, for writing", g57_memory_import(gpu, fresh(2 * PAGE), other, 2 * PAGE, true, &made), kIOReturnNotPrivileged);
        at = fresh(2 * PAGE), NEED(g57_memory_import(gpu, at, other, 2 * PAGE, false, &made));
        const struct piece reads = {at, made.bytes, other, made.handle};
        struct g57_request *q = request(queue);
        uint64_t number;
        item(q, compute(one(&jobs, 0, jobs.gpu + 4096, 5))), range(q, &reads, G57_WRITES, 0, 64);
        same("naming them as written", g57_submit_request(gpu, q, &number), kIOReturnNotPrivileged);
        q->range[0].access = G57_READS, check(!run(q).result, "naming them as read is right");
        const struct g57_record r = run_item(compute(one(&jobs, 0, at + 64, 1)));
        check(r.result == G57_PAGE_FAULT && !strcmp((char *)other, "nobody changes this") && !other[64], "pages%s, imported for reading: writing there is a %s", k ? " that can only be read" : "", g57_result_name(r.result));
        NEED(g57_free(gpu, reads.handle));
    }

    /* What can't be had */
    at = fresh(PAGES * PAGE);
    uint8_t *const hole = own_pages(3 * PAGE);
    if (munmap(hole + PAGE, PAGE)) exit(1);
    const struct { const char *what; struct g57_import in; IOReturn want; } NO[] = {
        {"an odd place", {at, (uintptr_t)mine + 4096, PAGE, 1, 0}, kIOReturnBadArgument}, {"an odd size", {at, (uintptr_t)mine, 4096, 1, 0}, kIOReturnBadArgument}, {"no bytes", {at, (uintptr_t)mine, 0, 1, 0}, kIOReturnBadArgument},
        {"an odd address", {at + 4096, (uintptr_t)mine, PAGE, 1, 0}, kIOReturnBadArgument}, {"place 0", {at, 0, PAGE, 1, 0}, kIOReturnBadArgument}, {"over 2^64", {at, 0ull - PAGE, 2 * PAGE, 1, 0}, kIOReturnBadArgument},
        {"`writes` of 2", {at, (uintptr_t)mine, PAGE, 2, 0}, kIOReturnBadArgument}, {"a word that is not 0", {at, (uintptr_t)mine, PAGE, 1, 1}, kIOReturnBadArgument}, {"where something is", {p.gpu, (uintptr_t)mine, PAGE, 1, 0}, kIOReturnBadArgument},
        {"where the program has nothing", {at, (uintptr_t)hole + PAGE, PAGE, 0, 0}, kIOReturnNotPrivileged}, {"with a hole in it", {at, (uintptr_t)hole, 3 * PAGE, 1, 0}, kIOReturnNotPrivileged},
        {"the kernel's memory", {at, 0xfffffe0007004000ull, PAGE, 0, 0}, kIOReturnNotPrivileged}};
    for (unsigned i = 0; i < sizeof(NO) / sizeof(*NO); i++) {
        size_t size = sizeof(made);
        same(NO[i].what, IOConnectCallMethod(gpu, G57_MEMORY_IMPORT, NULL, 0, &NO[i].in, sizeof(NO[i].in), NULL, NULL, &made, &size), NO[i].want);
    }

    unsigned right = 0;
    for (unsigned n = 0; n < 200 * rounds; n++) { /* freed right behind a job, and the same pages again for the next */
        at = fresh(PAGE), NEED(g57_memory_import(gpu, at, mine, PAGE, true, &made));
        struct g57_request *q = request(queue);
        item(q, compute(chain(&jobs, 0, 64, at, 8, n))), range(q, &(struct piece){.handle = made.handle}, G57_WRITES, 0, PAGE);
        const uint64_t number = submit(q);
        NEED(g57_free(gpu, made.handle));
        bool good = !finish(queue, page, number).result;
        for (unsigned i = 0; i < 64; i++) good &= o[i] == n + i;
        right += good;
    }
    check(right == 200 * rounds, "%u of %u times right when they are freed behind a job", right, 200 * rounds);
}

static IOReturn wait_kind(uint32_t which, uint32_t kind, uint64_t value, uint64_t ms) { return g57_wait_for(gpu, &(struct g57_point){which, kind, value}, 1, true, ms * 1000); }
static void t_turn(void) {
    uint32_t t, second, heap;
    const volatile uint64_t *v;
    const volatile struct g57_queue_page *second_page;
    start(), NEED(g57_timeline_create(gpu, &t, &v)), NEED(g57_queue_create(gpu, G57_NORMAL, &second, &second_page)), NEED(g57_heap_create(gpu, 1ull << 41, 2 << 20, &heap));
    const uint64_t n = jobs_for(20);
    const struct piece slow = piece(n * JOB + PAGE, G57_DATA, G57_WRITE_COMBINED), more = piece(PAGE, G57_DATA, G57_WRITE_COMBINED), cached = piece(PAGE, G57_DATA, G57_CACHED);
    const uint64_t out = slow.gpu + n * JOB;

    /* A queue waits for another one, half of the time for a submission that comes later */
    unsigned right = 0;
    uint64_t a = 0, b = 0;
    const uint64_t base = page->finished;
    struct g57_request *q;
    for (unsigned i = 0; i < 20 * rounds; i++) {
        for (unsigned k = 0; k < 2; k++) {
            if (k == i % 2) q = request(queue), item(q, compute(chain(&slow, 0, n, out, 0, 0))), a = submit(q);
            else q = request(second), item(q, compute(one(&more, 0, out, 1ull << 40 | i))), waits(q, queue, base + i + 1), b = submit(q);
        }
        const struct g57_record y = finish(second, second_page, b), x = g57_record_of(page, a);
        right += a == base + i + 1 && x.number == a && !x.result && !y.result && y.gpu_start >= x.gpu_end && *cell(&slow, n * JOB / 8) == (1ull << 40 | i);
    }
    check(right == 20 * rounds, "%u of %u times a queue waits for a submission of another one", right, 20 * rounds);

    /* Admitted: nothing to wait for any more but the GPU */
    q = request(queue), waits(q, t, 1), item(q, compute(chain(&slow, 0, n, out, 0, 0))), a = submit(q);
    same("what waits for a timeline isn't admitted", wait_kind(queue, G57_ADMITTED, a, 20), kIOReturnTimeout);
    NEED(g57_signal(gpu, t, 1)), same("then it is", wait_kind(queue, G57_ADMITTED, a, 2000), 0);
    check(page->finished < a && page->admitted >= a, "and that is before it has ended: %llu admitted, %llu ended", (unsigned long long)page->admitted, (unsigned long long)page->finished);
    NEED(wait_queue(queue, a, 5000));
    same("one that isn't there yet", wait_kind(queue, G57_ADMITTED, a + 1, 20), kIOReturnTimeout);

    /* A long chain, and behind it pixels that are done at once, or nothing at all: the later signal comes later */
    for (int k = 0; k < 2; k++) {
        uint64_t value = *v;
        right = 0;
        for (unsigned i = 0; i < 20 * rounds; i++, value += 2) {
            q = request(queue), item(q, compute(chain(&slow, 0, n, out, 0, 0))), signals(q, t, value + 1), a = submit(q);
            q = request(queue), signals(q, t, value + 2);
            if (!k) item(q, pass_of(0, one(&more, 1, more.gpu + 8192, i), 0));
            b = submit(q), NEED(wait_kind(t, G57_REACHED, value + 2, 5000));
            right += page->finished >= a && g57_record_of(page, a).number == a, NEED(wait_queue(queue, b, 5000));
        }
        check(right == 20 * rounds, "%u of %u times the signal of %s comes after that of a long one before", right, 20 * rounds, k ? "a submission without items" : "a short pass");
    }

    /* Ranges that only the last, empty submission names. The CPU has the lines in its cache */
    right = 0;
    for (unsigned i = 0; i < 200 * rounds; i++) {
        volatile uint64_t *const o = cell(&cached, 0);
        bool good = true;
        for (unsigned k = 0; k < 64; k++) o[8 * k] = ~0ull;
        q = request(queue), range(q, &cached, G57_READS, 0, 4096), NEED(run(q).result); /* out of the cache, or those lines may fall on the GPU's later */
        for (unsigned k = 0; k < 64; k++) good &= o[8 * k] == ~0ull;
        q = request(queue), item(q, compute(chain(&more, 32, 32, cached.gpu, 64, i))), (void)submit(q);
        q = request(queue), range(q, &cached, G57_WRITES, 0, 4096), good &= !run(q).result;
        for (unsigned k = 0; k < 64; k++) good &= o[8 * k] == (k < 32 ? i + k : ~0ull);
        right += good;
    }
    check(right == 200 * rounds, "%u of %u times the CPU sees what was written when a submission without items names it", right, 200 * rounds);
}

static void t_parts(void) {
    uint32_t t;
    const volatile uint64_t *v;
    start(), NEED(g57_timeline_create(gpu, &t, &v));
    const struct piece p = piece(64 * JOB + 4096, G57_DATA, G57_WRITE_COMBINED);
    const uint64_t out = p.gpu + 64 * JOB;
    volatile uint64_t *const o = cell(&p, 64 * JOB / 8);
    unsigned right = 0, cancelled = 0, later = 0;
    for (unsigned n = 0; n < 50 * rounds; n++) {
        const bool fails = n % 2, gone = n % 4 == 3; /* `gone`: the first has ended long ago when the others come */
        uint64_t number[4];
        struct g57_record r[4];
        for (int i = 0; i < 4; i++) o[i] = 0;
        for (int i = 0; i < 4; i++) { /* three parts, and one that has nothing to do with them */
            struct g57_request *q = request(queue);
            q->head.flags = i == 1 || i == 2 ? G57_CONTINUES : 0;
            item(q, compute(one(&p, i, !i && fails ? p.gpu + p.bytes : out + 8 * i, n + 1))), signals(q, t, 4 * n + i + 1), number[i] = submit(q);
            if (!i && gone) NEED(wait_queue(queue, number[0], 5000)), usleep(2000);
        }
        for (int i = 0; i < 4; i++) r[i] = finish(queue, page, number[i]);
        bool good = r[0].result == (fails ? G57_PAGE_FAULT : G57_OK) && !r[3].result && o[3] == n + 1 && *v == 4 * n + 4;
        for (int i = 1; i < 3; i++) good &= r[i].result == (fails ? G57_CANCELLED : G57_OK) && o[i] == (fails ? 0 : n + 1), cancelled += r[i].result == G57_CANCELLED;
        for (int i = 1; i < 3 && !fails; i++) later += r[i].gpu_start >= r[i - 1].gpu_end;
        right += good;
    }
    check(right == 50 * rounds, "%u of %u times three parts and one more are right; %u parts were cancelled behind one that failed", right, 50 * rounds, cancelled);
    check(later == 50 * rounds, "%u of %u times a part began after the one before had ended", later, 50 * rounds);

    /* What is to be cancelled waits for its points as well: later ones count on that */
    const uint64_t value = *v;
    struct g57_request *q = request(queue);
    item(q, compute(one(&p, 0, p.gpu + p.bytes, 1)));
    const uint64_t first = submit(q);
    q = request(queue), q->head.flags = G57_CONTINUES, waits(q, t, value + 1), signals(q, t, value + 2), item(q, compute(one(&p, 1, out, 1)));
    const uint64_t second = submit(q);
    check(finish(queue, page, first).result == G57_PAGE_FAULT && wait_queue(queue, second, 50) == kIOReturnTimeout && *v == value, "the part behind a failed one waits for its point");
    NEED(g57_signal(gpu, t, value + 1));
    check(finish(queue, page, second).result == G57_CANCELLED && !wait_kind(t, G57_REACHED, value + 2, 1000), "then it is cancelled, and signals");
}

/* ---- what macOS has for all its programs. On this computer: fake_g57.h ---- */

#ifdef __APPLE__
typedef const void *Ref;
extern Ref CFDictionaryCreateMutable(Ref, long, const void *, const void *), CFNumberCreate(Ref, long, const void *);
extern void CFDictionarySetValue(Ref, Ref, Ref);
extern const char kCFTypeDictionaryKeyCallBacks[], kCFTypeDictionaryValueCallBacks[];
extern const Ref kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat, kIOSurfaceIsGlobal, kCFBooleanTrue;
extern Ref IOSurfaceCreate(Ref), IOSurfaceLookup(uint32_t);
extern uint32_t IOSurfaceGetID(Ref);
extern void *IOSurfaceGetBaseAddress(Ref);
extern int IOSurfaceLock(Ref, uint32_t, uint32_t *), IOSurfaceUnlock(Ref, uint32_t, uint32_t *);
enum { LOCK_READS = 1, LOCK_AVOIDS_SYNC = 2 };

static Ref surface_make(int width, int height) { /* any program can look it up by its number */
    const Ref d = CFDictionaryCreateMutable(NULL, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
    const Ref key[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat};
    const int value[] = {width, height, 4, 'BGRA'};
    for (int i = 0; i < 4; i++) CFDictionarySetValue(d, key[i], CFNumberCreate(NULL, 9 /* int */, &value[i]));
    CFDictionarySetValue(d, kIOSurfaceIsGlobal, kCFBooleanTrue);
    const Ref s = IOSurfaceCreate(d);
    if (!s) say("WRONG", "no surface"), exit(1);
    return s;
}
/* IOSurfaceSharedEvent, without a compiler for Objective-C */
static void *message(const void *to, const char *name, uint64_t argument) {
    static void *(*send)(const void *, const void *, uint64_t);
    static const void *(*selector)(const char *);
    if (!send) send = (void *(*)(const void *, const void *, uint64_t))dlsym(RTLD_DEFAULT, "objc_msgSend"), selector = (const void *(*)(const char *))dlsym(RTLD_DEFAULT, "sel_registerName");
    if (!send || !selector) say("WRONG", "there is no Objective-C"), exit(1);
    return send(to, selector(name), argument);
}
typedef const void *Event;
static Event event_new(void) {
    const void *(*const class_)(const char *) = (const void *(*)(const char *))dlsym(RTLD_DEFAULT, "objc_getClass");
    const Event e = class_ ? message(message(class_("IOSurfaceSharedEvent"), "alloc", 0), "init", 0) : NULL;
    if (!e) say("WRONG", "no shared event"), exit(1);
    return e;
}
static uint32_t event_port(Event e) { return (uint32_t)(uintptr_t)message(e, "eventPort", 0); }
static uint64_t event_value(Event e) { return (uint64_t)(uintptr_t)message(e, "signaledValue", 0); }
static void event_signal(Event e, uint64_t value) { (void)message(e, "setSignaledValue:", value); }
static void event_free(Event e) { (void)message(e, "release", 0); }
static uint32_t surface_id(unsigned i) {
    static Ref s[16];
    return IOSurfaceGetID(s[i] ? s[i] : (s[i] = surface_make(64, 64)));
}
#else
typedef uint32_t Event;
static Event event_new(void) { return fake_event_new(); }
static uint32_t event_port(Event e) { return e; }
static uint64_t event_value(Event e) { return fake_event_value(e); }
static void event_signal(Event e, uint64_t value) { fake_event_signal(e, value); }
static void event_free(Event e) { fake_event_free(e); }
static uint32_t surface_id(unsigned i) { return i + 1; }
bool fake_surface_memory(uint32_t surface, void **at, uint64_t *bytes) {
    static _Alignas(PAGE) uint8_t memory[16][PAGE];
    return surface && surface <= 16 && (*at = memory[surface - 1], *bytes = PAGE, true);
}
#endif
static struct piece piece_of(uint32_t surface, bool writes) {
    struct g57_memory_made made;
    const uint64_t at = fresh(64 << 20);
    NEED(g57_memory_surface(gpu, at, surface, writes, &made));
    return (struct piece){at, made.bytes, (uint8_t *)(uintptr_t)made.cpu, made.handle};
}
static void uses(struct g57_request *q, const struct piece *p, uint32_t access) { q->surface[q->head.surfaces++] = (struct g57_surface){p->handle, access}; }

static bool event_reaches(Event e, uint64_t value) {
    for (const uint64_t began = now_us(); event_value(e) < value;) if (now_us() - began > 2000000) return false;
    return true;
}
static void t_events(void) {
    uint32_t t, theirs, handle;
    io_connect_t other;
    start(), NEED(g57_open(G57_DRAW, &other));
    const Event e = event_new();
    const uint32_t port = event_port(e);
    NEED(g57_timeline_event(gpu, port, &t)), NEED(g57_timeline_event(other, port, &theirs));
    for (int i = 0; i < 3; i++) check(g57_timeline_event(gpu, (const uint32_t[]){0, ~0u, 0x12340003}[i], &handle) != 0, "%s is no event", (const char *[]){"port 0", "a dead port", "a port that isn't there"}[i]);
#ifdef __APPLE__
    check(g57_timeline_event(gpu, mach_task_self(), &handle) != 0, "nor is the program's own port");
#endif
    NEED(g57_signal(gpu, t, 5)), check(event_value(e) == 5, "a signal to the timeline is one to the event: %llu", (unsigned long long)event_value(e));
    same("and another program's timeline of the same event is there", g57_wait_for(other, &(struct g57_point){.timeline = theirs, .value = 5}, 1, true, 0), 0);
    NEED(g57_signal(other, theirs, 3)), check(event_value(e) == 5, "it doesn't go back: %llu", (unsigned long long)event_value(e));
    same("value 6 isn't there", wait_kind(t, G57_REACHED, 6, 20), kIOReturnTimeout);

    struct sleeper s = {.timeline = t, .value = 6, .connection = gpu};
    pthread_t thread;
    pthread_create(&thread, NULL, sleeps, &s), usleep(20000), event_signal(e, 6), pthread_join(thread, NULL);
    check(!s.result && s.took < 1000000, "a signal from outside wakes who waits: %#x after %.1f ms", (unsigned)s.result, s.took / 1000.0);

    /* The program, the GPU and the other connection take turns */
    uint64_t value = 6;
    unsigned right = 0;
    const struct piece p = piece(PAGE, G57_DATA, G57_WRITE_COMBINED);
    const io_connect_t mine = gpu;
    const uint32_t my_queue = queue;
    const volatile struct g57_queue_page *const my_page = page;
    uint32_t their_queue;
    const volatile struct g57_queue_page *their_page;
    NEED(g57_queue_create(other, G57_NORMAL, &their_queue, &their_page));
    for (unsigned n = 0; n < 200 * rounds; n++, value += 3) {
        uint64_t a, b;
        *cell(&p, 512) = 0;
        struct g57_request *q = request(their_queue);
        waits(q, theirs, value + 2), signals(q, theirs, value + 3), NEED(g57_submit_request(other, q, &b));
        q = request(my_queue), waits(q, t, value + 1), signals(q, t, value + 2), item(q, compute(one(&p, 0, p.gpu + 4096, value))), a = submit(q);
        const bool early = my_page->finished >= a || *cell(&p, 512);
        event_signal(e, value + 1);
        if (!event_reaches(e, value + 3) || early || *cell(&p, 512) != value || my_page->finished < a) break;
        right++;
    }
    check(right == 200 * rounds, "%u of %u times the program, the GPU and another connection take turns", right, 200 * rounds);

    /* Nobody's handle any more, but a submission still waits, and another signals */
    struct g57_request *q = request(queue);
    waits(q, t, value + 1), signals(q, t, value + 2);
    const uint64_t number = submit(q);
    NEED(g57_free(gpu, t)), event_signal(e, value + 1);
    check(!finish(queue, page, number).result && event_reaches(e, value + 2), "a timeline that is freed behind a submission still does its work");
    value += 2;
    /* A connection that closes gives up what waits, and its signals come, or the other one would wait for ever */
    q = request(their_queue), waits(q, theirs, value + 1000), signals(q, theirs, value + 1);
    uint64_t lost;
    NEED(g57_submit_request(other, q, &lost)), NEED(g57_timeline_event(mine, port, &t)), NEED(IOServiceClose(other));
    same("what a closed connection was to signal comes", wait_kind(t, G57_REACHED, value + 1, 2000), 0);
    event_signal(e, value + 2000), check(works(), "and the value it waited for does no harm later");

    /* Events come and go while somebody waits for them */
    right = 0;
    for (unsigned n = 0; n < 500 * rounds; n++) {
        const Event short_ = event_new();
        uint32_t queue_, h;
        const volatile struct g57_queue_page *page_;
        NEED(queue_later(&queue_, &page_)), NEED(g57_timeline_event(gpu, event_port(short_), &h));
        q = request(queue_), waits(q, h, 1 + n % 3), (void)submit(q);
        if (n % 2) event_signal(short_, 1 + n % 2);
        NEED(g57_free(gpu, h)), NEED(g57_free(gpu, queue_)), event_free(short_), right++;
    }
    check(works(), "%u events that went while a submission waited for them", right);
}

static void t_many(void) {
    static struct piece p[G57_SURFACES];
    start();
    for (unsigned i = 0; i < G57_SURFACES; i++) p[i] = piece_of(surface_id(i % 16), true);
    uint32_t second;
    const volatile struct g57_queue_page *second_page;
    NEED(g57_queue_create(gpu, G57_NORMAL, &second, &second_page));
    const uint64_t n = jobs_for(5);
    const struct piece slow = piece(n * JOB, G57_DATA, G57_WRITE_COMBINED), jobs = piece(PAGE, G57_DATA, G57_WRITE_COMBINED);
    unsigned right = 0;
    for (unsigned i = 0; i < 20 * rounds; i++) { /* the second uses 255 that nobody writes, and one that the first does */
        const unsigned which = dice() % G57_SURFACES;
        struct g57_request *q = request(queue);
        item(q, compute(chain(&slow, 0, n, p[which].gpu, 0, i)));
        for (unsigned k = 0; k < G57_SURFACES; k++) uses(q, &p[k], k % 16 == which % 16 ? G57_WRITES : G57_READS);
        const uint64_t a = submit(q);
        q = request(second), item(q, compute(one(&jobs, 0, jobs.gpu + 4096, i)));
        for (unsigned k = 0; k < G57_SURFACES; k++) uses(q, &p[(k + i) % G57_SURFACES], G57_READS);
        const struct g57_record y = finish(second, second_page, submit(q)), x = g57_record_of(page, a);
        right += x.number == a && !x.result && !y.result && y.gpu_start >= x.gpu_end;
    }
    check(right == 20 * rounds, "%u of %u times one with 256 surfaces waits for another that writes one of them", right, 20 * rounds);
    struct g57_request *q = request(queue);
    uint64_t number;
    for (unsigned k = 0; k < G57_SURFACES; k++) uses(q, &p[k], G57_READS);
    q->head.surfaces++, same("257 surfaces", g57_submit_request(gpu, q, &number), kIOReturnBadArgument);
    q->head.surfaces--, q->surface[200].access = 4, same("one of 256 with an access that nobody knows", g57_submit_request(gpu, q, &number), kIOReturnBadArgument);
}

/* ---- what goes wrong ---- */

static void t_faults(void) {
    enum { NOTHING, ZERO, FAR, READ_ONLY, CODE, CHAIN, TYPE, KINDS };
    static const char *const WHAT[KINDS] = {"a page that isn't there", "address 64", "an address of 2^50", "memory that it only reads", "code", "a chain that isn't there", "a job of no type"};
    uint32_t timeline, second;
    const volatile uint64_t *value;
    const volatile struct g57_queue_page *second_page;
    struct g57_counters a = {0}, z = {0};
    const unsigned TIMES = 100 * rounds;
    start(), NEED(g57_timeline_create(gpu, &timeline, &value)), NEED(g57_queue_create(gpu, G57_NORMAL, &second, &second_page));
    const struct piece p = piece(PAGE, G57_DATA, G57_WRITE_COMBINED), good = piece(PAGE, G57_DATA, G57_WRITE_COMBINED), tables = piece(PAGE, G57_TABLES, G57_WRITE_COMBINED), code = piece(PAGE, G57_CODE, G57_WRITE_COMBINED);
    *cell(&tables, 5) = *cell(&code, 5) = 0x1234;
    const uint64_t to[KINDS] = {p.gpu + p.bytes + 64, 64, 1ull << 50, tables.gpu + 40, code.gpu + 40, 0, p.gpu + PAGE - 8};
    const bool root = counters(&a);
    for (int k = 0; k < KINDS; k++) {
        unsigned right = 0, after = 0, aside = 0;
        struct g57_record r = {0};
        for (unsigned n = 0; n < TIMES; n++) {
            volatile uint64_t *const o = cell(&p, 1024);
            struct g57_request *q = request(queue);
            o[0] = o[1] = o[2] = 0, *cell(&good, 1024) = 0;
            uint64_t wrong = one(&p, 1, to[k], 1);
            if (k == CHAIN) wrong = p.gpu + p.bytes;
            if (k == TYPE) ((volatile uint32_t *)(p.cpu + JOB))[4] = 1 << 16;
            item(q, compute(one(&p, 0, p.gpu + 8192, 1))), item(q, compute(wrong))->after = 1, item(q, compute(one(&p, 2, p.gpu + 8192 + 8, 1)))->after = 2, signals(q, timeline, *value + 1);
            const uint64_t was = *value, number = submit(q);
            q = request(second), item(q, compute(one(&good, 0, good.gpu + 8192, n + 1)));
            const uint64_t beside = submit(q);
            r = finish(queue, page, number);
            /* for the two in the middle nothing says which it is */
            const bool expected = k == TYPE ? r.result == G57_JOB_FAULT : k == CHAIN || k == FAR ? r.result == G57_PAGE_FAULT || r.result == G57_JOB_FAULT : r.result == G57_PAGE_FAULT && r.address >> 12 == to[k] >> 12;
            right += expected && r.item == 1 && o[0] == 1 && !o[1] && *value == was + 1;
            aside += !finish(second, second_page, beside).result && *cell(&good, 1024) == n + 1;
            after += works();
        }
        check(right == TIMES && after == TIMES && aside == TIMES, "%s: %u of %u as it should be (%s, status %#x, address %#llx, item %u); the next job right %u times, one beside it %u", WHAT[k], right, TIMES,
              g57_result_name(r.result), r.status, (unsigned long long)r.address, r.item, after, aside);
    }
    check(*cell(&tables, 5) == 0x1234 && *cell(&code, 5) == 0x1234, "tables and code are as they were");
    if (root && counters(&z)) say("info", "%llu faults, %llu of the bus, %llu hard stops, %llu times started again", (unsigned long long)(z.faults - a.faults), (unsigned long long)(z.bus_faults - a.bus_faults),
                                  (unsigned long long)(z.hard_stops - a.hard_stops), (unsigned long long)(z.resets - a.resets));
}

/* A chain that leads to itself. Somebody else works beside it. The G57 does not run a job again whose header says that it is done: status 0x58. What really
 * never ends is in native_long.c */
static void t_endless(void) {
    struct g57_counters a = {0}, z = {0};
    uint32_t heap;
    start(), NEED(g57_heap_create(gpu, 1ull << 41, 2 << 20, &heap));
    const bool root = counters(&a);
    const struct piece p = piece(PAGE, G57_DATA, G57_WRITE_COMBINED);
    for (int k = 0; k < 3; k++) {
        const uint64_t loop = chain(&p, 0, 8, p.gpu + 8192, 8, 1), other = one(&p, 20, p.gpu + 8192, 1);
        ((volatile uint32_t *)(p.cpu + 7 * JOB))[6] = (uint32_t)loop, ((volatile uint32_t *)(p.cpu + 7 * JOB))[7] = (uint32_t)(loop >> 32);
        const pid_t beside = spawn("=beside", "4", NULL);
        const uint64_t began = now_us();
        const struct g57_record r = run_item(k == 0 ? compute(loop) : k == 1 ? pass_of(loop, other, heap) : pass_of(0, loop, 0));
        const double took = (now_us() - began) / 1e6;
        const int status = ended(beside);
        check((r.result == G57_TOO_LONG || (r.result == G57_JOB_FAULT && r.status == 0x58)) && took < 12 && works(), "a chain in a circle, of %s: %s after %.2f s, status %#x, and the next job is right", (const char *[]){"compute jobs", "vertices", "pixels"}[k], g57_result_name(r.result), took, r.status);
        check(!status, "the program beside it: %#x", status);
    }
    if (root && counters(&z)) say("info", "%llu hard stops, %llu times started again, %llu of %llu soft stops worked", (unsigned long long)(z.hard_stops - a.hard_stops), (unsigned long long)(z.resets - a.resets),
                                  (unsigned long long)(z.stopped - a.stopped), (unsigned long long)(z.stops_asked - a.stops_asked));
}

/* With astro_gpurest=1 the GPU has no power 50 ms after its last job */
static void t_rests(void) {
    enum { TIMES = 200 };
    struct g57_counters a = {0}, z = {0};
    start();
    const struct piece p = piece(2 * PAGE, G57_DATA, G57_WRITE_COMBINED);
    unsigned right = 0;
    uint64_t longest = 0;
    const bool root = counters(&a);
    for (unsigned n = 0; n < TIMES * rounds; n++) {
        usleep(70000 + n % 16 * 1000);
        const uint64_t began = now_us();
        right += !run_item(compute(one(&p, 0, p.gpu + PAGE, n + 1))).result && *cell(&p, PAGE / 8) == n + 1;
        if (now_us() - began > longest) longest = now_us() - began;
    }
    if (root) NEED(!counters(&z));
    check(right == TIMES * rounds, "%u of %u jobs right after a pause, the longest took %llu us; without power %llu times, started again %llu times", right, TIMES * rounds, (unsigned long long)longest,
          (unsigned long long)(z.power_offs - a.power_offs), (unsigned long long)(z.resets - a.resets));
}

/* ---- side by side ---- */

static int by_size(const void *a, const void *b) { return (*(const uint64_t *)a > *(const uint64_t *)b) - (*(const uint64_t *)a < *(const uint64_t *)b); }
/* A long chain of a low priority, and short jobs of a higher one that must not wait for it. Every job writes a place of its own, so one that is lost shows */
static void t_turns(void) {
    struct g57_counters a = {0}, z = {0};
    uint32_t low, heap;
    const volatile struct g57_queue_page *low_page;
    start(), NEED(g57_queue_create(gpu, G57_BACKGROUND, &low, &low_page)), NEED(g57_heap_create(gpu, 1ull << 41, 2 << 20, &heap));
    const uint64_t n = jobs_for(300);
    const struct piece p = piece(n * (JOB + 8) + PAGE, G57_DATA, G57_WRITE_COMBINED), small = piece(PAGE, G57_DATA, G57_WRITE_COMBINED);
    for (int k = 0; k < 3; k++) {
        static uint64_t times[100000];
        unsigned count = 0, wrong = 0;
        uint64_t lost = 0;
        const bool root = counters(&a);
        for (unsigned round = 0; round < 3 * rounds; round++) {
            const uint64_t out = p.gpu + n * JOB, value = (uint64_t)(round + 1) << 40;
            memset(p.cpu + n * JOB, 0, n * 8);
            const uint64_t big = chain(&p, 0, n, out, 8, value);
            struct g57_request *q = request(low);
            item(q, k == 0 ? compute(big) : k == 1 ? pass_of(big, one(&small, 1, small.gpu + 4096, 1), heap) : pass_of(0, big, 0));
            uint64_t number;
            NEED(g57_submit_request(gpu, q, &number));
            while (low_page->finished < number && count < 100000) {
                const uint64_t began = now_us();
                const uint64_t c = one(&small, 0, small.gpu + 8192, ++count);
                q = request(queue), item(q, k == 2 ? pass_of(0, c, 0) : compute(c)); /* in the same slot */
                const struct g57_record r = run(q);
                times[count - 1] = now_us() - began, wrong += r.result || *cell(&small, 1024) != count;
                usleep(100 + dice() % 900);
            }
            const struct g57_record r = finish(low, low_page, number);
            wrong += r.result != 0;
            for (uint64_t i = 0; i < n; i++) lost += *cell(&p, n * JOB / 8 + i) != value + i;
        }
        qsort(times, count, sizeof(*times), by_size);
        check(!wrong && !lost, "%s of 300 ms, %u short jobs in front of it: %u wrong, %llu of its %llu values lost", (const char *[]){"compute", "vertices", "pixels"}[k], count, wrong, (unsigned long long)lost, (unsigned long long)n);
        check(count >= 10 && times[count / 2] < 20000, "a short one took %.2f ms, the longest %.2f", times[count / 2] / 1000.0, times[count - 1] / 1000.0);
        if (root && counters(&z)) say("info", "%llu stops asked for, %llu stopped, %llu ended before, %llu hard; longest %llu us", (unsigned long long)(z.stops_asked - a.stops_asked), (unsigned long long)(z.stopped - a.stopped),
                                      (unsigned long long)(z.ended_first - a.ended_first), (unsigned long long)(z.hard_stops - a.hard_stops), (unsigned long long)z.longest_stop_us);
    }
}

/* For so many seconds: memory comes and goes, chains of all kinds, and every value is looked at. 'faulty': now and then one fails on purpose */
static void work(unsigned ms, uint32_t level, bool faulty) {
    uint32_t own, heap;
    const volatile struct g57_queue_page *own_page;
    uint64_t done = 0, longest = 0, failed = 0;
    start(), dice_state = (uint32_t)getpid() | 1;
    NEED(g57_queue_create(gpu, level, &own, &own_page)), NEED(g57_heap_create(gpu, 1ull << 41, 4 << 20, &heap));
    const uint64_t began = now_us(), mark = (uint64_t)getpid() << 32;
    uint64_t last_fault = began;
    while (now_us() - began < ms * 1000ull) {
        enum { N = 500 };
        const struct piece p = piece(N * JOB * 2 + N * 8, G57_DATA, dice() % 2 ? G57_CACHED : G57_WRITE_COMBINED);
        for (int k = 0; k < 8; k++) {
            const unsigned n = 1 + dice() % N;
            const uint64_t out = p.gpu + 2 * N * JOB, value = mark + dice();
            const bool breaks = faulty && now_us() - last_fault > 1000000;
            volatile uint64_t *const o = cell(&p, 2 * N * JOB / 8);
            for (unsigned i = 0; i < n; i++) o[i] = 0;
            const uint64_t c = chain(&p, 0, n, breaks ? p.gpu + p.bytes : out, 8, value), d = one(&p, N, out, value);
            struct g57_request *q = request(own);
            item(q, k % 3 == 0 ? compute(c) : k % 3 == 1 ? pass_of(c, d, heap) : pass_of(0, c, 0));
            range(q, &p, G57_READS | G57_WRITES, 0, p.bytes);
            uint64_t number;
            if (g57_submit_request(gpu, q, &number)) q->head.ranges = 0, number = submit(q); /* write-combined memory has none */
            const uint64_t sent = now_us();
            const struct g57_record r = finish(own, own_page, number);
            const uint64_t took = now_us() - sent;
            bool good = r.result == (breaks ? G57_PAGE_FAULT : G57_OK);
            for (unsigned i = 0; i < n && !breaks; i++) good &= o[i] == value + i;
            if (!good) say("WRONG", "program %d after %llu: %s, status %#x, address %#llx", (int)getpid(), (unsigned long long)done, g57_result_name(r.result), r.status, (unsigned long long)r.address), exit(1);
            if (breaks) last_fault = now_us(), failed++;
            done++, longest = took > longest ? took : longest;
        }
        NEED(g57_free(gpu, p.handle));
    }
    say("info", "program %d, priority %u: %llu submissions right, %llu of them faults on purpose; the longest took %.1f ms", (int)getpid(), level, (unsigned long long)done, (unsigned long long)failed, longest / 1000.0);
}
static void r_beside(const char *s) { work((unsigned)atoi(s) * 1000, G57_NORMAL, false); }
static void r_program(const char *kind) { work(seconds * 1000, kind[0] == '0' ? G57_BACKGROUND : G57_NORMAL, kind[1] == 'f'); }
static void t_programs(void) {
    struct g57_counters before = {0}, z;
    const bool root = counters(&before);
    pid_t pid[12];
    int wrong = 0;
    for (int i = 0; i < 12; i++) pid[i] = spawn("=program", (const char *[]){"0", "1", "0", "1", "1f", "1"}[i % 6], NULL);
    for (int i = 0; i < 12; i++) wrong += ended(pid[i]) != 0;
    check(!wrong, "12 programs for %u s, two of them with faults: %d failed", seconds, wrong);
    if (!root || !counters(&z)) return;
    check(z.resets == before.resets, "the GPU started again %llu times", (unsigned long long)(z.resets - before.resets));
    nothing_left(&before, "them");
}

/* Ends in the middle of its work, by its parent's hand */
static void r_victim(const char *kind) {
    uint32_t heap;
    start(), NEED(g57_heap_create(gpu, 1ull << 41, 256 << 20, &heap));
    enum { N = 30000 };
    const struct piece p = piece(N * JOB + PAGE, G57_DATA, G57_CACHED);
    const uint64_t out = p.gpu + N * JOB, c = *kind == '3' ? chain(&p, 0, 128, 1ull << 41, 2 << 20, 1) : chain(&p, 0, N, out, 0, 1); /* 3: waits for the tiler's memory again and again */
    for (uint64_t last = 0;;) {
        struct g57_request *q = request(queue);
        item(q, *kind == '0' ? compute(c) : *kind == '2' ? pass_of(0, c, 0) : pass_of(c, one(&p, N, out, 1), heap)), range(q, &p, G57_READS | G57_WRITES, 0, p.bytes);
        last = submit(q);
        if (last == 1) (void)!write(1, "+", 1);
        if (last > 8) (void)wait_queue(queue, last - 8, 1000);
    }
}
static void t_killed(void) {
    static const char *const KIND[] = {"compute", "vertices", "pixels", "waiting for the tiler's memory"};
    struct g57_counters before = {0};
    start(), check(works(), "a job before");
    const bool root = counters(&before);
    for (int k = 0; k < 4; k++) {
        const unsigned TIMES = 100 * rounds;
        const uint64_t began = now_us();
        unsigned killed = 0, right = 0;
        for (unsigned n = 0; n < TIMES; n++) {
            int ends[2];
            char c = 0;
            if (pipe(ends)) exit(1);
            /* its "+" says that it has begun */
            const int out = dup(1);
            fflush(stdout), dup2(ends[1], 1), close(ends[1]);
            const pid_t pid = spawn("=victim", (const char[]){(char)('0' + k), 0}, NULL);
            dup2(out, 1), close(out);
            const bool began_ = read(ends[0], &c, 1) == 1 && c == '+';
            usleep(dice() % 20000), kill(pid, SIGKILL);
            const int status = ended(pid);
            killed += began_ && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL, close(ends[0]), right += works();
        }
        check(killed == TIMES && right == TIMES, "%u of %u killed in the middle of %s, %u good jobs after that, %.1f ms each", killed, TIMES, KIND[k], right, (now_us() - began) / 1000.0 / TIMES);
    }
    if (root) nothing_left(&before, "them");
}

/* ---- pictures of macOS ---- */

#ifdef __APPLE__
static struct piece surface_piece(Ref s, bool writes) { return piece_of(IOSurfaceGetID(s), writes); }
static uint64_t first_word(Ref s, uint32_t options) {
    uint32_t seed;
    if (IOSurfaceLock(s, options, &seed)) return say("WRONG", "IOSurfaceLock with %u fails", options), bad = 1, 0;
    const uint64_t v = *(volatile uint64_t *)IOSurfaceGetBaseAddress(s);
    IOSurfaceUnlock(s, options, &seed);
    return v;
}

/* The CPU writes, the GPU writes, the CPU reads. A surface is cached memory like any other: its range has to be named */
static unsigned surface_rounds(Ref s, const struct piece *p, const struct piece *jobs, unsigned times, bool named) {
    unsigned right = 0, told = 0;
    for (unsigned n = 0; n < times; n++) {
        IOSurfaceLock(s, 0, NULL), *(volatile uint64_t *)IOSurfaceGetBaseAddress(s) = 5, IOSurfaceUnlock(s, 0, NULL);
        struct g57_request *q = request(queue);
        item(q, compute(one(jobs, 0, p->gpu, 1000 + n))), uses(q, p, G57_WRITES);
        if (named) range(q, p, G57_READS | G57_WRITES, 0, p->bytes);
        const struct g57_record r = run(q);
        const uint64_t word = first_word(s, LOCK_READS);
        if (!r.result && word == 1000 + n) {
            right++;
        } else if (told++ < 4) {
            usleep(1000);
            say("info", "round %u: %s, the CPU reads %llu, and 1 ms later %llu", n, g57_result_name(r.result), (unsigned long long)word, (unsigned long long)first_word(s, LOCK_READS));
        }
    }
    return right;
}

static void t_surfaces(void) {
    struct g57_memory_made made;
    start();
    const Ref s = surface_make(256, 256);
    const struct piece jobs = piece(64 * JOB, G57_DATA, G57_WRITE_COMBINED), p = surface_piece(s, true), reads = surface_piece(s, false);
    check(p.bytes >= 256 * 256 * 4 && p.bytes % PAGE == 0, "a surface of 256 x 256 as memory: %llu bytes", (unsigned long long)p.bytes);
    unsigned right = surface_rounds(s, &p, &jobs, 500 * rounds, true);
    check(right == 500 * rounds, "%u of %u times the CPU reads what the GPU wrote", right, 500 * rounds);
    say("info", "without naming the range %u of 200", surface_rounds(s, &p, &jobs, 200, false));
    struct g57_request *q = request(queue);
    item(q, compute(one(&jobs, 0, reads.gpu, 1)));
    check(run(q).result == G57_PAGE_FAULT, "one that the GPU may only read can't be written");
    uint64_t number;
    q = request(queue), uses(q, &reads, G57_WRITES), same("nor be named as written", g57_submit_request(gpu, q, &number), kIOReturnNotPrivileged);
    check(!nothing_at(p.gpu + p.bytes) && g57_memory_surface(gpu, p.gpu + p.bytes, surface_id(1), true, &made), "the page behind it belongs to it, too");
    check(g57_memory_surface(gpu, fresh(64 << 20), 0, true, &made) && g57_memory_surface(gpu, fresh(64 << 20), 0x7ffffff0, true, &made), "surfaces that don't exist are refused");
    /* Whoever keeps a copy of a surface looks at its seed to see whether that is still right */
    uint32_t seed[4] = {0};
    for (int i = 0; i < 4; i++) { /* nothing, the GPU reads, the GPU writes */
        q = request(queue), item(q, compute(one(&jobs, 0, i == 2 ? p.gpu : jobs.gpu + 4096, 1))), uses(q, &p, i == 2 ? G57_WRITES : G57_READS);
        if (i == 2) range(q, &p, G57_WRITES, 0, 64);
        if (i) check(!run(q).result, "a job that %s it", i == 2 ? "writes" : "reads");
        IOSurfaceLock(s, LOCK_READS, &seed[i]), IOSurfaceUnlock(s, LOCK_READS, NULL);
    }
    check(seed[1] == seed[0] && seed[2] != seed[1] && seed[3] == seed[2], "its seed moves when the GPU has written, and only then: %u, %u, %u, %u", seed[0], seed[1], seed[2], seed[3]);
    size_t (*const row)(Ref) = (size_t (*)(Ref))dlsym(RTLD_DEFAULT, "IOSurfaceGetBytesPerRow");
    for (int width = 1; row && width < 40; width += 13) check(row(surface_make(width, 8)) % 64 == 0, "rows of %d pixels take a multiple of 64 bytes: %zu", width, row(surface_make(width, 8)));
    /* Two connections, one surface: the reader's submission waits for the writer's by itself */
    const uint64_t n = jobs_for(50);
    const struct piece slow = piece(n * JOB, G57_DATA, G57_WRITE_COMBINED);
    const io_connect_t first = gpu;
    const uint32_t first_queue = queue;
    const volatile struct g57_queue_page *const first_page = page;
    start();
    const struct piece theirs = surface_piece(s, false), more = piece(2 * PAGE, G57_DATA, G57_WRITE_COMBINED);
    right = 0;
    for (unsigned i = 0; i < 20 * rounds; i++) {
        uint64_t writer, reader;
        q = request(first_queue), item(q, compute(chain(&slow, 0, n, p.gpu, 0, i))), uses(q, &p, G57_WRITES), NEED(g57_submit_request(first, q, &writer));
        q = request(queue), item(q, compute(one(&more, 0, more.gpu + PAGE, i))), uses(q, &theirs, G57_READS), reader = submit(q);
        const struct g57_record r = finish(queue, page, reader), w = g57_record_of(first_page, writer);
        right += w.number == writer && !w.result && !r.result && r.gpu_start >= w.gpu_end;
    }
    check(right == 20 * rounds, "%u of %u times a reader in another connection comes after the writer", right, 20 * rounds);
}

/* Another program locks a surface while a slow job writes it. Does the system wait for the job? (build/step3-plan/STAGE0.md asks) */
static void r_locks(const char *argument) {
    unsigned id = 0, options = 0;
    char c;
    sscanf(argument, "%u %u", &id, &options);
    const Ref s = IOSurfaceLookup(id);
    if (!s) say("WRONG", "the second program can't look up surface %u", id), exit(1);
    (void)first_word(s, options); /* everything is loaded now */
    printf("+"), fflush(stdout);
    if (read(0, &c, 1) != 1) exit(1);
    uint32_t seed;
    const uint64_t began = now_us();
    const int r = IOSurfaceLock(s, options, &seed);
    const uint64_t locked = now_us(), word = *(volatile uint64_t *)IOSurfaceGetBaseAddress(s);
    IOSurfaceUnlock(s, options, &seed);
    printf("%d %llu %llu %llu\n", r, (unsigned long long)began, (unsigned long long)locked, (unsigned long long)word), fflush(stdout);
}
static void t_locks(void) {
    start();
    const Ref s = surface_make(256, 256);
    const uint64_t n = jobs_for(1000);
    const struct piece p = surface_piece(s, true), slow = piece(n * JOB, G57_DATA, G57_WRITE_COMBINED);
    for (uint32_t options = 0; options < 4; options++) for (int writes = 1; writes >= 0; writes--) {
        char argument[40], text[200] = "", c;
        int to, from[2];
        if (writes == 0 && options > 1) continue;
        snprintf(argument, sizeof(argument), "%u %u", IOSurfaceGetID(s), options);
        if (pipe(from)) exit(1);
        const int out = dup(1);
        fflush(stdout), dup2(from[1], 1), close(from[1]);
        const pid_t pid = spawn("=locks", argument, &to);
        dup2(out, 1), close(out);
        if (read(from[0], &c, 1) != 1 || c != '+') { say("WRONG", "the second program doesn't start"), bad = 1, ended(pid); return; }
        struct g57_request *q = request(queue);
        item(q, compute(chain(&slow, 0, n, writes ? p.gpu : p.gpu + 64, 0, 1))), uses(q, &p, writes ? G57_WRITES : G57_READS);
        const uint64_t sent = now_us(), number = submit(q);
        while (page->admitted < number) usleep(100);
        usleep(50000), (void)!write(to, "+", 1);
        ssize_t got = 0, k;
        while (got < (ssize_t)sizeof(text) - 1 && (k = read(from[0], text + got, sizeof(text) - 1 - (size_t)got)) > 0) got += k;
        const bool still = page->finished < number; /* when the second program had ended */
        const struct g57_record r = finish(queue, page, number);
        int result = -1;
        unsigned long long began = 0, locked = 0, word = 0;
        sscanf(text, "%d %llu %llu %llu", &result, &began, &locked, &word), close(to), close(from[0]), ended(pid);
        say(r.result || result ? "WRONG" : "info", "the job %s the surface for %.0f ms; a lock with options %u asked for after %.0f ms came %.1f ms later (%d), %s the job's end. It saw value %llu of %llu",
            writes ? "writes" : "reads", (r.gpu_end - r.gpu_start) / 1000.0, options, (began - sent) / 1000.0, (locked - began) / 1000.0, result, still ? "before" : "after", word, (unsigned long long)n);
        bad |= r.result || result;
        if (locked < r.gpu_end && locked - sent < 50000) say("WRONG", "the lock came before the job was on its way"), bad = 1;
        if (r.gpu_end - r.gpu_start < 200000) say("WRONG", "the job is too short to say anything"), bad = 1;
    }
}
#else
static void t_surfaces(void) { say("info", "only in macOS"); }
static void t_locks(void) { say("info", "only in macOS"); }
static void r_locks(const char *argument) { (void)argument; }
#endif

/* ---- all ---- */

static const struct { const char *name; void (*run)(void); const char *what; } ALL[] = {
    {"info", t_info, "what the driver says about the GPU"},
    {"memory", t_memory, "memory, and what can't be had"},
    {"calls", t_calls, "calls with everything that is wrong"},
    {"rights", t_rights, "who may do what"},
    {"limits", t_limits, "how much one program can have"},
    {"purge", t_purge, "memory that macOS may take"},
    {"race", t_race, "freeing in two threads, and behind a job"},
    {"connections", t_connections, "opening and closing"},
    {"opens", t_opens, "opening while closed ones are still going"},
    {"jobs", t_jobs, "jobs and passes, and addresses"},
    {"order", t_order, "what comes after what"},
    {"points", t_points, "timelines and waiting"},
    {"caches", t_caches, "the CPU's caches"},
    {"heap", t_heap, "the tiler's memory"},
    {"behind", t_behind, "the page behind memory"},
    {"import", t_import, "the program's own pages"},
    {"turn", t_turn, "queues as points, and submissions without items"},
    {"parts", t_parts, "submissions in parts"},
    {"events", t_events, "IOSurface's shared events"},
    {"many", t_many, "submissions with 256 surfaces"},
    {"surfaces", t_surfaces, "IOSurfaces"},
    {"faults", t_faults, "jobs that go wrong"},
    {"endless", t_endless, "jobs that never end"},
    {"rests", t_rests, "jobs after pauses, when the GPU may be without power"},
    {"turns", t_turns, "a long job gives way to short ones"},
    {"programs", t_programs, "many programs"},
    {"killed", t_killed, "programs that end in the middle"},
    {"locks", t_locks, "does another program's IOSurfaceLock wait for a job that writes the surface?"},
};
/* "=counters -": what the driver has now, for ../../metal-test/stress.sh */
static void show_counters(const char *argument) {
    (void)argument;
    struct g57_counters c;
    if (!counters(&c)) { bad = 2, printf("no counters\n"); return; }
    printf("programs %llu connections %llu queues %llu objects %llu bytes %llu leaving %llu\n", (unsigned long long)c.programs, (unsigned long long)c.connections, (unsigned long long)c.queues,
           (unsigned long long)c.objects, (unsigned long long)c.bytes, (unsigned long long)c.retiring);
    printf("submissions %llu chains %llu faults %llu bus faults %llu hard stops %llu resets %llu, longest stop %llu us\n", (unsigned long long)c.submissions, (unsigned long long)c.chains,
           (unsigned long long)c.faults, (unsigned long long)c.bus_faults, (unsigned long long)c.hard_stops, (unsigned long long)c.resets, (unsigned long long)c.longest_stop_us);
}
static const struct { const char *name; void (*run)(const char *); } ROLES[] = {{"=counters", show_counters}, {"=writes", r_writes}, {"=beside", r_beside}, {"=program", r_program}, {"=victim", r_victim}, {"=locks", r_locks}};
enum { TESTS = sizeof(ALL) / sizeof(*ALL) };

int main(int argc, char **argv) {
    static char path[4096];
#ifdef __APPLE__
    uint32_t size = sizeof(path);
    if (_NSGetExecutablePath(path, &size)) return 2;
#else
    if (readlink("/proc/self/exe", path, sizeof(path) - 1) < 0) return 2;
#endif
    self = path, signal(SIGPIPE, SIG_IGN);
    if (getenv("ROUNDS")) rounds = (unsigned)atoi(getenv("ROUNDS"));
    if (getenv("SECONDS")) seconds = (unsigned)atoi(getenv("SECONDS"));
    if (!rounds || !seconds) return 2;
    if (argc == 3 && argv[1][0] == '=') {
        alarm(seconds + 120);
        for (unsigned i = 0; i < sizeof(ROLES) / sizeof(*ROLES); i++) if (!strcmp(argv[1], ROLES[i].name)) return ROLES[i].run(argv[2]), bad;
        for (unsigned i = 0; i < TESTS; i++) if (!strcmp(argv[1], "=test") && !strcmp(argv[2], ALL[i].name)) return alarm(300 * rounds + seconds), ALL[i].run(), bad;
        return 2;
    }
    int wrong = 0, ran = 0;
    for (unsigned i = 0; i < TESTS; i++) {
        bool wanted = argc < 2;
        for (int k = 1; k < argc; k++) wanted |= !strcmp(argv[k], ALL[i].name);
        if (!wanted) continue;
        printf("%s: %s\n", ALL[i].name, ALL[i].what);
        const int status = ended(spawn("=test", ALL[i].name, NULL));
        if (WIFSIGNALED(status)) say("WRONG", "died of signal %d", WTERMSIG(status));
        wrong += status != 0, ran++;
    }
    printf("%d of %d tests have a mistake\n", wrong, ran);
    return wrong != 0 || !ran;
}
