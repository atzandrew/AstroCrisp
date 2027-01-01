/* SPDX-License-Identifier: MIT */
/* kernel.h on our own kernel driver in macOS. The program chooses the GPU's addresses, so the tests can ask what Linux could not:
 *
 * HIGH=1: all but the code is above 4 GB. 2: the code, too. 3: all but the code above 2^40. 4: just below 2^47, which is the end
 * CACHED=1: memory that the CPU caches, and every submission names what the GPU reads and writes. Otherwise write-combined
 * READ_ONLY=0: memory that the GPU only reads is mapped as writable: tells whether a fault comes from that */
#include "kernel.h"

#include <stdio.h>
#include <stdlib.h>

#include "g57_client.h"
#include "genxml/gen_macros.h"
#include "job_check.h"
#include "pan_samples.h"

static io_connect_t gpu;
static struct memory all[4096];
static unsigned count;
static bool dry, cached, read_only;
static int check; /* as with Linux: JOB_CHECK=0 is off, 2 says at the end what was checked */
static struct job_gpu cores;
static struct job_counts total;
static unsigned chains;
static uint32_t queue;
static const volatile struct g57_queue_page *page;
static uint64_t next[2]; /* addresses: all but code, code */
enum { GAP = G57_PAGE }; /* behind each piece, so that what goes over an end faults */

static unsigned setting(const char *name, unsigned otherwise) { return getenv(name) ? (unsigned)atoi(getenv(name)) : otherwise; }
static void at_end(void) {
    fprintf(stderr, "job check: %u chains, %u jobs, of them %u compute, %u draws, %u passes: nothing wrong\n", chains, total.jobs, total.compute, total.draws, total.fragment);
}

/* Nothing crosses a border of 4 GB: the hardware counts some addresses with 32 bits. Code also crosses none of 16 MB, and begins and ends away from those
 * of 4 GB. Heaps lie on 2 MB */
static uint64_t place(uint64_t size, bool code, uint64_t align) {
    uint64_t at = (next[code] + align - 1) & ~(align - 1);
    if (at >> 32 != (at + size + GAP) >> 32) at = (((at >> 32) + 1) << 32) + MAX2(align, GAP);
    if (code && size <= 1 << 24 && at >> 24 != (at + size - 1) >> 24) at = ((at >> 24) + 1) << 24;
    return next[code] = at + size + GAP, at;
}

bool gpu_open(struct mali_gpu *to) {
    static const uint64_t BASE[][2] = {{1ull << 30, G57_LOWEST}, {1ull << 32, G57_LOWEST}, {1ull << 36, (1ull << 35) + G57_LOWEST}, {1ull << 40, G57_LOWEST}, {G57_HIGHEST - (64ull << 30), G57_LOWEST}};
    struct g57_info info;
    if (gpu) return false;
    const IOReturn r = g57_open(G57_DRAW, &gpu);
    if (r) return fprintf(stderr, "no connection to %s: %#x\n", G57_SERVICE, (unsigned)r), false;
    if (g57_info_of(gpu, &info) || info.version != G57_VERSION || g57_queue_create(gpu, setting("PRIORITY", G57_NORMAL), &queue, &page)) return false;
    memcpy(next, BASE[MIN2(setting("HIGH", 0), ARRAY_SIZE(BASE) - 1)], sizeof(next));
    dry = getenv("NO_GPU") != NULL, cached = setting("CACHED", 0), read_only = setting("READ_ONLY", 1), check = (int)setting("JOB_CHECK", 1);
    *to = (struct mali_gpu){.cores = (uint32_t)__builtin_popcount(info.cores), .core_range = info.cores ? 32u - (uint32_t)__builtin_clz(info.cores) : 0, .threads = info.threads,
        .group_threads = info.group_threads, .registers = info.thread_features & 0xffff, .tasks = MAX2(info.thread_features >> 24, 1), .stacks = info.stacks,
        .tiler_levels = info.tiler_features >> 8 & 15};
    /* as in panfrost.c */
    if (!to->threads) to->threads = 512;
    if (!to->group_threads) to->group_threads = to->threads;
    if (!to->registers) to->registers = 32 * to->threads;
    if (!to->stacks) to->stacks = to->threads;
    cores = (struct job_gpu){.threads = to->threads, .group_threads = to->group_threads, .cores = to->core_range};
    const struct memory positions = gpu_memory(pan_sample_positions_buffer_size(), MEMORY_READ);
    if (!info.cores || !positions.at.gpu) return false;
    pan_upload_sample_positions(positions.at.cpu), to->sample_positions = positions.at.gpu;
    return true;
}

struct memory gpu_memory(uint64_t size, unsigned flags) {
    struct memory m = {.size = (size + G57_PAGE - 1) & ~(uint64_t)(G57_PAGE - 1), .flags = flags};
    const bool code = flags & MEMORY_CODE, hidden = flags & MEMORY_GPU_ONLY;
    struct g57_memory_made made;
    if (!size || count == ARRAY_SIZE(all)) return (struct memory){0};
    m.at.gpu = place(m.size, code, G57_PAGE);
    const IOReturn r = g57_memory_create(gpu, m.at.gpu, m.size, code ? G57_CODE : flags & MEMORY_READ && read_only ? G57_TABLES : G57_DATA,
                                         hidden ? G57_NO_CPU : cached ? G57_CACHED : G57_WRITE_COMBINED, &made);
    if (r || (!made.cpu && !hidden)) return fprintf(stderr, "no memory: %#llx bytes at %#llx: %#x\n", (unsigned long long)m.size, (unsigned long long)m.at.gpu, (unsigned)r), (struct memory){0};
    m.at.cpu = (void *)(uintptr_t)made.cpu, m.handle = made.handle;
    return all[count++] = m;
}
struct mali_heap gpu_heap(uint64_t size) {
    struct mali_heap h = {.size = size};
    const uint64_t at = place(size, false, 2 << 20);
    if (count == ARRAY_SIZE(all) || g57_heap_create(gpu, at, size, &h.handle)) return (struct mali_heap){0};
    all[count++] = (struct memory){.at.gpu = at, .size = size, .handle = h.handle, .flags = MEMORY_GPU_ONLY};
    return h.gpu = at, h;
}
struct mali_ptr gpu_block(void *context, uint32_t size, uint32_t *got) {
    const struct memory m = gpu_memory(MAX2(size, 1u << 20), *(const unsigned *)context); /* not too small: a submission names at most 1,024 */
    *got = (uint32_t)m.size;
    return m.at;
}

/* As the hook before panfrost's submit call. The program ends, since a wrong job says that the driver is broken */
static void look(uint64_t chain, bool fragment) {
    static struct job_memory memory[ARRAY_SIZE(all)];
    char why[512] = "";
    struct job_counts n = {0};
    if (!check || !chain) return;
    for (unsigned i = 0; i < count; i++) memory[i] = (struct job_memory){.gpu = all[i].at.gpu, .size = all[i].size, .cpu = all[i].at.cpu, .no_execute = !(all[i].flags & MEMORY_CODE)};
    const char *wrong = jobs_places(all, count, chain);
    if (!wrong && job_check(&cores, memory, count, chain, fragment, &n, why, sizeof(why))) {
        if (!chains++ && check > 1) atexit(at_end);
        total.jobs += n.jobs, total.compute += n.compute, total.draws += n.draws, total.fragment += n.fragment;
        return;
    }
    fflush(stdout), fprintf(stderr, "JOB REFUSED: %s\n", wrong ? wrong : why), fflush(stderr);
    _Exit(70);
}

const char *gpu_run(const struct mali_work *work, unsigned ms) {
    static struct g57_request q;
    static char text[256];
    const bool pass = work->fragment;
    uint64_t number;
    look(work->first, false), look(work->fragment, true);
    if (!work->first && !pass) return NULL;
    q.head = (struct g57_submit){.version = G57_VERSION, .queue = queue, .items = 1};
    q.item[0] = (struct g57_item){.kind = pass ? G57_PASS : G57_COMPUTE, .heap = work->heap.handle, .first = work->first, .fragment = work->fragment};
    for (unsigned i = 0; i < count && cached; i++) {
        if (!all[i].at.cpu) continue;
        if (q.head.ranges == G57_RANGES) return "more pieces of memory than a submission can name";
        q.range[q.head.ranges++] = (struct g57_range){all[i].handle, all[i].flags & (MEMORY_READ | MEMORY_CODE) ? G57_READS : G57_READS | G57_WRITES, 0, all[i].size};
    }
    IOReturn r = g57_submit_request(gpu, &q, &number);
    if (r) return snprintf(text, sizeof(text), "refused: %#x", (unsigned)r), text;
    /* longer than the kernel's own limit, so that it is the kernel that says what has become of it */
    r = g57_wait_for(gpu, &(struct g57_point){.timeline = queue, .value = number}, 1, true, (ms + 10000ull) * 1000);
    if (r == kIOReturnTimeout) { /* with other programs it gets only its share of the GPU. A minute more tells slow from stuck */
        fprintf(stderr, "  info   not done after %u ms\n", ms + 10000);
        r = g57_wait_for(gpu, &(struct g57_point){.timeline = queue, .value = number}, 1, true, 60000000);
        if (!r) { const struct g57_record d = g57_record_of(page, number); fprintf(stderr, "  info   it ended, %.1f ms from its start to its end on the GPU: %s\n", (double)(d.gpu_end - d.gpu_start) / 1e3, g57_result_name(d.result)); }
    }
    if (r) return snprintf(text, sizeof(text), "did not end: %#x", (unsigned)r), text;
    const struct g57_record record = g57_record_of(page, number);
    if (record.number != number) return snprintf(text, sizeof(text), "the record of %llu is that of %llu", (unsigned long long)number, (unsigned long long)record.number), text;
    const char *draws = dry || !work->first ? NULL : jobs_fault(all, count, work->first), *wrong = draws || dry || !pass ? draws : jobs_fault(all, count, work->fragment);
    if (!record.result && !wrong) return NULL;
    snprintf(text, sizeof(text), "%s, status %#x, address %#llx; %s%s", g57_result_name(record.result), record.status, (unsigned long long)record.address,
             !pass || !wrong ? "" : draws ? "the draws: " : "the pixels: ", wrong ? wrong : "the jobs say nothing");
    return text;
}

bool gpu_counted(struct gpu_counts *to) { /* only for root */
    static io_connect_t c;
    struct g57_counters now;
    if ((!c && g57_open(G57_MEASURE, &c)) || g57_counters_of(c, &now)) return false;
    *to = (struct gpu_counts){now.stops_asked, now.stopped, now.ended_first, now.hard_stops, now.resets};
    return true;
}
