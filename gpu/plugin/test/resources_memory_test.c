/* SPDX-License-Identifier: MIT */
/* memory.c, blocks.c and tables.c in plain C, with a kernel that is made here: it checks every address it is asked for, and is sometimes slow to forget one. The
 * submissions are two numbers, 'given' and 'ended'. What was given back stays marked with the number of that time, and nobody may get it before that has ended. */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "../resources/memory.h"
#include "check.h"

/* ---- submissions ---- */

static _Atomic uint64_t given = 1, ended;
uint64_t g57m_given(struct g57m_device *d) { return atomic_load(&given); }
uint64_t g57m_ended(struct g57m_device *d) { return atomic_load(&ended); }

/* ---- the kernel ---- */

enum { OBJECTS = 4096 };
static struct object { uint64_t from, bytes; void *cpu; uint8_t state, kind, cpu_kind; uint32_t freed; } object[OBJECTS]; /* state 1: mapped, 2: freed, and not quite forgotten */
static pthread_mutex_t kernel_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t objects, busy;
static _Atomic uint32_t surfaces, imports;
static uint64_t bytes_now, limit = ~0ull;
static bool read_only_import;
static enum { AT_ONCE, AT_TIMES, STUBBORN } slow; /* stubborn: what was freed is only forgotten when three others were, too */
static uint32_t frees;
static uint32_t last_object;

static enum g57k_result map(uint64_t address, uint64_t bytes, uint8_t kind, uint8_t cpu, void *own, struct g57_memory_made *made) {
    enum g57k_result r = G57K_OK;
    pthread_mutex_lock(&kernel_lock);
    CHECK(!(address % G57_PAGE) && !(bytes % G57_PAGE) && bytes && address >= G57_LOWEST && address + bytes <= G57_HIGHEST, "address %#lx, %#lx bytes", address, bytes);
    uint32_t place = 0;
    for (uint32_t i = 1; i < OBJECTS && i <= last_object + 1; i++) {
        struct object *const o = &object[i];
        if (o->state == 2 && (slow == STUBBORN ? frees >= o->freed + 3 : rand() % 4 == 0)) o->state = 0; /* forgotten */
        if (!o->state) { if (!place) place = i; continue; }
        if (address < o->from + o->bytes && o->from < address + bytes) {
            CHECK(o->state == 2, "%#lx is mapped already", address);
            r = G57K_BUSY, busy++;
        }
        if (o->state == 1 && !(kind == G57_TABLES && o->kind == G57_TABLES)) /* the pieces of a table have to */
            CHECK(address + bytes != o->from && o->from + o->bytes != address, "no gap at %#lx", address);
    }
    if (bytes_now + bytes > limit) r = G57K_NO_MEMORY;
    if (!r && !place) r = G57K_NO_MEMORY;
    if (!r) {
        void *const at = own ? own : cpu == G57_NO_CPU ? NULL : mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        object[place] = (struct object){address, bytes, at, 1, kind, own ? 99 : cpu};
        *made = (struct g57_memory_made){(uintptr_t)at, bytes, place, 0};
        if (place > last_object) last_object = place;
        bytes_now += bytes, objects++;
    }
    pthread_mutex_unlock(&kernel_lock);
    return r;
}
enum g57k_result g57k_memory(struct g57k *k, uint64_t a, uint64_t b, enum g57_kind kind, enum g57_cpu cpu, struct g57_memory_made *m) { return map(a, b, kind, cpu, NULL, m); }
enum g57k_result g57k_surface(struct g57k *k, uint64_t a, uint32_t surface, bool writes, struct g57_memory_made *m) {
    if (surface == 13) return G57K_REFUSED;
    const enum g57k_result r = map(a, surface == 14 ? 20 * G57_PAGE : 4 * G57_PAGE, G57_DATA, G57_CACHED, NULL, m);
    if (!r) surfaces++;
    return r;
}
enum g57k_result g57k_import(struct g57k *k, uint64_t a, void *cpu, uint64_t b, bool writes, struct g57_memory_made *m) {
    if (writes && read_only_import) return G57K_REFUSED;
    return imports++, map(a, b, G57_DATA, G57_CACHED, cpu, m);
}
void g57k_free(struct g57k *k, uint32_t handle) {
    pthread_mutex_lock(&kernel_lock);
    CHECK(handle && handle < OBJECTS && object[handle].state == 1, "freed twice: %u", handle);
    struct object *const o = &object[handle];
    if (o->cpu && o->cpu_kind != 99) munmap(o->cpu, o->bytes);
    o->state = slow ? 2 : 0, o->freed = ++frees, bytes_now -= o->bytes, objects--;
    pthread_mutex_unlock(&kernel_lock);
}

/* ---- Mesa's half, as far as it matters here: an entry says what it is for ---- */

struct mali_ptr mali_take(struct mali_pool *p, uint32_t size, uint32_t align) {
    const uint32_t skip = -(uint32_t)p->at.gpu & (align - 1);
    if (!p->at.gpu || (uint64_t)skip + size > p->left) {
        p->at = p->more(p->context, size, &p->left);
        if (!p->at.gpu) return p->left = 0, p->at;
        return mali_take(p, size, align);
    }
    const struct mali_ptr r = {p->at.gpu + skip, (uint8_t *)p->at.cpu + skip};
    p->at.gpu = r.gpu + size, p->at.cpu = (uint8_t *)r.cpu + size, p->left -= skip + size;
    return r;
}
bool mali_tables_make(struct mali_tables *t, struct mali_pool *pool, struct mali_ptr texture, uint32_t textures, struct mali_ptr sampler, uint32_t samplers) {
    *t = (struct mali_tables){.gpu = mali_take(pool, 128, 64).gpu, .texture = texture, .sampler = sampler, .textures = textures, .samplers = samplers};
    return t->gpu;
}
uint32_t mali_view_size(const struct mali_texture *t, const struct mali_view *v, bool writes) { return v->levels * 32; }
bool mali_view_describe(const struct mali_texture *t, const struct mali_view *v, bool writes, uint64_t pixels, struct mali_ptr parts, void *entry) {
    if (!pixels) return false;
    for (uint32_t i = 0; i < (writes ? 1 + v->levels : 1); i++) for (unsigned w = 0; w < 4; w++) ((uint64_t *)entry)[4 * i + w] = pixels + i;
    return true;
}
void mali_sampler_entry(const struct mali_sampler *s, void *entry) { memset(entry, 0, 32), memcpy(entry, &s->lod_min, 8), ((uint8_t *)entry)[8] = s->address[0] + 1; }

/* ---- who has what: for each 128 bytes, or for each entry ---- */

enum { MINE = 1 };
struct page { uint64_t number; _Atomic uint64_t mark[128]; }; /* 0: never used. 2 * n: was given back when n were given; 1: taken */
static struct page *pages;
enum { PAGES = 1 << 16 };
static pthread_mutex_t page_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t *mark(uint64_t gpu) {
    const uint64_t n = gpu / G57_PAGE + 1;
    pthread_mutex_lock(&page_lock);
    uint32_t i = (uint32_t)(n * 0x9e3779b97f4a7c15ull >> 48);
    while (pages[i].number && pages[i].number != n) i = (i + 1) % PAGES;
    pages[i].number = n;
    pthread_mutex_unlock(&page_lock);
    return &pages[i].mark[gpu % G57_PAGE / 128];
}
static void taken(uint64_t gpu, uint64_t bytes, uint64_t done) {
    for (uint64_t at = gpu; at < gpu + bytes; at += 128) {
        const uint64_t was = atomic_exchange(mark(at), MINE);
        CHECK(was != MINE, "%#lx is somebody else's", at);
        CHECK(was == MINE || was / 2 <= done, "%#lx was given back at %lu, and only %lu have ended", at, was / 2, done);
    }
}
static void back(uint64_t gpu, uint64_t bytes, bool now) {
    const uint64_t n = now ? 0 : atomic_load(&given);
    for (uint64_t at = gpu; at < gpu + bytes; at += 128) CHECK(atomic_exchange(mark(at), 2 * n) == MINE, "%#lx wasn't taken", at);
}

/* ---- tests ---- */

static struct g57_info info = {.largest_memory = 1 << 28, .memory_limit = 1 << 30};
static struct g57m_device device = {.info = &info};
static unsigned next(unsigned *seed) { return *seed = *seed * 1664525u + 1013904223u, *seed >> 8; }

struct worker { unsigned seed; uint32_t steps; bool threads; };
/* Takes and gives at random. Every piece has its number in it, and keeps it */
static void *work(void *of) {
    struct worker w = *(struct worker *)of;
    enum { HAVE = 600 };
    static const uint64_t window[G57M_PLACES] = {[G57M_CODE] = 16 << 20, [G57M_LOCAL] = 1ull << 32};
    struct have { struct g57m_piece p; uint64_t asked, value; } *const have = calloc(HAVE, sizeof(*have));
    for (uint32_t n = 0; n < w.steps; n++) {
        struct have *const h = &have[next(&w.seed) % HAVE];
        if (next(&w.seed) % 8 == 0) {
            if (next(&w.seed) % 2) atomic_fetch_add(&given, 1);
            else {
                uint64_t e = atomic_load(&ended), g = atomic_load(&given);
                if (e < g) atomic_compare_exchange_strong(&ended, &e, e + 1 + next(&w.seed) % (g - e));
            }
        }
        if (h->asked) {
            if (h->p.cpu) {
                bool same = true;
                for (uint64_t i = 0; i < h->asked / 8; i += h->asked > 4096 ? 61 : 1) same &= ((uint64_t *)h->p.cpu)[i] == h->value;
                CHECK(same, "somebody wrote into a piece");
            }
            const bool now = next(&w.seed) % 16 == 0;
            back(h->p.gpu, h->p.bytes, now);
            now ? g57m_give_now(&device, &h->p) : g57m_give(&device, &h->p);
            h->asked = 0;
            continue;
        }
        const enum g57m_place place = next(&w.seed) % G57M_PLACES;
        const unsigned r = next(&w.seed) % 1000;
        const uint64_t bytes = r < 900 ? 1 + next(&w.seed) % 3000 : r < 995 ? 1 + next(&w.seed) % 60000 : 1 + next(&w.seed) % 600000, align = 1ull << next(&w.seed) % 13;
        /* read before, so it can only be too small */
        if (!g57m_take(&device, place, bytes, align, &h->p)) { CHECK(0, "no memory for %lu", bytes); continue; }
        const uint64_t done = atomic_load(&ended);
        taken(h->p.gpu, h->p.bytes, done);
        CHECK(h->p.bytes >= bytes && !(h->p.gpu % align) && h->p.place == place && h->p.handle, "a piece of %lu at %#lx for %lu", h->p.bytes, h->p.gpu, bytes);
        CHECK(!window[place] || h->p.gpu / window[place] == (h->p.gpu + h->p.bytes - 1) / window[place], "%#lx crosses a border", h->p.gpu);
        const struct object *const o = &object[h->p.handle];
        if (!w.threads) CHECK(o->from + h->p.offset == h->p.gpu && h->p.offset + h->p.bytes <= o->bytes && (!h->p.cpu || (uint8_t *)o->cpu + h->p.offset == h->p.cpu), "the place in its object");
        if (!w.threads) CHECK(o->kind == (place == G57M_CODE ? G57_CODE : place == G57M_TABLES ? G57_TABLES : G57_DATA) &&
                              (o->cpu_kind == G57_CACHED) == (place == G57M_SHARED), "kind %u, cpu %u for %u", o->kind, o->cpu_kind, place);
        CHECK(!h->p.cpu == (place == G57M_LOCAL || (place == G57M_PRIVATE && !h->p.slab)), "an address for the CPU");
        h->asked = bytes & ~7ull, h->value = ((uint64_t)next(&w.seed) << 32 | n) + 1;
        if (h->p.cpu) {
            uint64_t sum = 0;
            for (uint64_t i = 0; i < h->p.bytes / 8; i++) sum |= ((uint64_t *)h->p.cpu)[i];
            CHECK(!sum, "place %u, a piece of %lu isn't clear", place, h->p.bytes);
            for (uint64_t i = 0; i < h->p.bytes / 8; i++) ((uint64_t *)h->p.cpu)[i] = h->value;
        }
        if (!h->asked) h->asked = 8;
    }
    for (struct have *h = have; h < have + HAVE; h++) if (h->asked) back(h->p.gpu, h->p.bytes, false), g57m_give(&device, &h->p);
    free(have);
    return NULL;
}

static void bits(void) {
    uint64_t b[4], seed = 1;
    for (unsigned round = 0; round < 20000; round++) {
        for (unsigned i = 0; i < 4; i++) seed = seed * 6364136223846793005ull + 1, b[i] = seed ^ seed >> 31, b[i] &= round % 3 ? b[i] >> 7 & b[i] << 9 : ~0ull, b[i] &= round % 5 ? ~0ull : 0;
        const uint32_t count = 1 + (uint32_t)(seed >> 40) % (round % 2 ? 130 : 9), align = 1u << (seed >> 50) % 5, from = (uint32_t)(seed >> 55) % 200, all = 250;
        uint32_t is = all;
        for (uint32_t at = (from + align - 1) & -align; at + count <= all && is == all; at += align) {
            bool good = true;
            for (uint32_t i = 0; i < count; i++) good &= !g57m_bit(b, at + i);
            if (good) is = at;
        }
        CHECK(g57m_bits_find(b, all, from, count, align) == is, "found %u and not %u", g57m_bits_find(b, all, from, count, align), is);
        uint64_t c[4];
        memcpy(c, b, 32), g57m_bits_set(c, from, count < 50 ? count : 50, round & 1);
        for (uint32_t i = 0; i < 256; i++) CHECK(g57m_bit(c, i) == (i - from < (count < 50 ? count : 50) ? (round & 1) : g57m_bit(b, i)), "bit %u", i);
    }
}

static void large(void) {
    struct g57m_piece a, b;
    CHECK(!g57m_take(&device, G57M_SHARED, 0, 1, &a) && !g57m_take(&device, G57M_SHARED, info.largest_memory + 1, 1, &a) && !g57m_take(&device, G57M_SHARED, ~0ull, 1, &a), "takes too much");
    CHECK(!g57m_take(&device, G57M_CODE, (16 << 20) + 1, 1, &a), "code over 16 MB");
    CHECK(g57m_take(&device, G57M_CODE, 10 << 20, 1, &a) && g57m_take(&device, G57M_CODE, 10 << 20, 1, &b) && a.gpu >> 24 == (a.gpu + a.bytes - 1) >> 24 && b.gpu >> 24 == (b.gpu + b.bytes - 1) >> 24, "code over a border");
    g57m_give(&device, &a), g57m_give(&device, &b);
    CHECK(g57m_take(&device, G57M_SHARED, 1 << 20, 1ull << 32, &a) && !(a.gpu << 32), "4 GB aligned");
    g57m_give_now(&device, &a);
    /* the same addresses again, but only when it is over */
    atomic_store(&ended, atomic_load(&given));
    CHECK(g57m_take_own(&device, G57M_PRIVATE, 100, 1, &a) && !a.cpu && a.bytes == G57_PAGE && !a.slab, "own");
    const uint64_t gpu = a.gpu;
    atomic_fetch_add(&given, 1), g57m_give(&device, &a);
    CHECK(g57m_take_own(&device, G57M_PRIVATE, 100, 1, &a) && a.gpu != gpu, "too early");
    atomic_store(&ended, atomic_load(&given));
    CHECK(g57m_take_own(&device, G57M_PRIVATE, 100, 1, &b) && b.gpu == gpu, "%#lx and not %#lx", b.gpu, gpu);
    g57m_give(&device, &a), g57m_give(&device, &b);
    uint64_t heap[3];
    for (unsigned i = 0; i < 3; i++) CHECK(g57m_take_addresses(&device, 1500ull << 20, 2 << 20, &heap[i]) && !(heap[i] % (2 << 20)) && heap[i] >> 32 == (heap[i] + (1500ull << 20) - 1) >> 32, "a heap at %#lx", heap[i]);
    CHECK(heap[1] >= heap[0] + (1500ull << 20), "heaps in each other");
    for (unsigned i = 0; i < 3; i++) g57m_give_addresses(&device, heap[i], 1500ull << 20);
    /* no memory: nothing stays behind */
    limit = bytes_now;
    const uint32_t before = objects;
    CHECK(!g57m_take(&device, G57M_SHARED, 1 << 20, 1, &a) && objects == before, "no memory");
    limit = ~0ull;
    CHECK(g57m_take(&device, G57M_SHARED, 1 << 20, 1, &a), "memory again");
    g57m_give(&device, &a);
}

static void imports_and_surfaces(void) {
    void *const pages_of_mine = aligned_alloc(G57_PAGE, 3 * G57_PAGE);
    struct g57m_piece p, q;
    bool writes;
    CHECK(g57m_take_import(&device, pages_of_mine, 3 * G57_PAGE, &writes, &p) && writes && p.cpu == pages_of_mine, "import");
    CHECK(g57m_take_import(&device, pages_of_mine, 3 * G57_PAGE, &writes, &q) && q.gpu != p.gpu, "the same pages twice");
    CHECK(!g57m_take_import(&device, (char *)pages_of_mine + 128, G57_PAGE, &writes, &q) && !g57m_take_import(&device, pages_of_mine, 100, &writes, &q), "half pages");
    read_only_import = true;
    struct g57m_piece r;
    CHECK(g57m_take_import(&device, pages_of_mine, G57_PAGE, &writes, &r) && !writes, "what can only be read");
    read_only_import = false;
    g57m_give(&device, &p), g57m_give(&device, &q), g57m_give(&device, &r);
    free(pages_of_mine);

    const uint32_t before = surfaces;
    struct g57m_resource *const a = g57m_take_surface(&device, 7, 60000, false), *const b = g57m_take_surface(&device, 7, 60000, false), *const c = g57m_take_surface(&device, 7, 60000, true);
    CHECK(a && a == b && c && c != a && surfaces == before + 2, "one mapping for each right");
    CHECK(a->root == a && c->root == a && !a->writable && c->writable && a->cached && a->surface == 7, "one root");
    g57m_drop(a), g57m_drop(b); /* it stays as the other one's root */
    struct g57m_resource *const e = g57m_take_surface(&device, 7, 60000, false);
    CHECK(e == a && surfaces == before + 2, "the root is found again");
    g57m_drop(e), g57m_drop(c);
    struct g57m_resource *const f = g57m_take_surface(&device, 7 + 256, 60000, true);
    CHECK(f && f->root == f && surfaces == before + 3, "gone at the end");
    g57m_drop(f);
    /* One whose last user has gone, but which is still in the list: what surface_gone() finds when another thread has the lock first */
    struct g57m_resource *const going = g57m_take_surface(&device, 9, 60000, true);
    const uint32_t then = surfaces;
    atomic_store(&going->object.references, 0);
    struct g57m_resource *const fresh = g57m_take_surface(&device, 9, 60000, true);
    CHECK(fresh && fresh != going && fresh->root == fresh && atomic_load(&going->object.references) == 0 && surfaces == then + 1, "one that is going was found");
    atomic_store(&going->object.references, 1);
    g57m_drop(going);
    struct g57m_resource *const again = g57m_take_surface(&device, 9, 60000, true);
    CHECK(again == fresh && surfaces == then + 1, "the new one stays in the list");
    g57m_drop(again), g57m_drop(fresh);
    CHECK(!g57m_take_surface(&device, 13, 60000, true) && !g57m_take_surface(&device, 14, 60000, true) && !g57m_take_surface(&device, 0, 60000, true), "refused, larger than it says, or none");
}

/* ---- tables ---- */

static uint64_t *entry(uint32_t handle) { /* as the GPU finds it */
    const struct mali_tables *const t = g57m_tables(&device);
    const uint64_t at = (handle >> 24 ? t->sampler.gpu : t->texture.gpu) + (handle & 0xffffff) * 32ull;
    for (uint32_t i = 1; i <= last_object; i++) if (object[i].state == 1 && at - object[i].from < object[i].bytes) return (uint64_t *)((uint8_t *)object[i].cpu + (at - object[i].from));
    return NULL;
}
static uint32_t texels(uint32_t handle) {
    const uint64_t at = g57m_tables(&device)->texels + handle * 4ull;
    for (uint32_t i = 1; i <= last_object; i++) if (object[i].state == 1 && at - object[i].from < object[i].bytes) return *(uint32_t *)((uint8_t *)object[i].cpu + (at - object[i].from));
    return ~0u;
}
static _Atomic uint64_t *user; /* of each entry, as 'mark' */
struct entries { uint32_t handle, count; uint64_t value; };
static void *tables_work(void *of) {
    struct worker w = *(struct worker *)of;
    enum { HAVE = 3000 };
    struct entries *const have = calloc(HAVE, sizeof(*have));
    struct mali_ptr parts = {1 << 20, NULL};
    const struct mali_texture t = {0};
    for (uint32_t n = 0; n < w.steps; n++) {
        struct entries *const h = &have[next(&w.seed) % HAVE];
        if (n % 16 == 0) atomic_fetch_add(&given, 1);
        if (n % 64 == 0) { uint64_t e = atomic_load(&ended), g = atomic_load(&given); if (e + 20 < g) atomic_compare_exchange_strong(&ended, &e, g - 20); }
        if (h->handle) {
            if (n % 32 == 0 && !w.threads) for (uint32_t i = 0; i < h->count; i++) { const uint64_t *const e = entry(h->handle + i); CHECK(e && e[0] == h->value + i && e[3] == e[0], "entry %u changed", h->handle); }
            for (uint32_t i = 0; i < h->count; i++) CHECK(atomic_exchange(&user[h->handle + i], 2 * atomic_load(&given)) == MINE, "entry %u wasn't taken", h->handle);
            g57m_give_entries(&device, h->handle, h->count), h->handle = 0;
            continue;
        }
        const bool writes = next(&w.seed) % 3 == 0;
        const struct mali_view v = {.levels = 1 + next(&w.seed) % 16};
        h->count = writes ? 1 + v.levels : 1, h->value = ((uint64_t)next(&w.seed) + 1) << 8;
        h->handle = g57m_describe(&device, &t, &v, writes, h->value, parts);
        const uint64_t done = atomic_load(&ended);
        CHECK(h->handle >= 32 && h->handle + h->count <= 1 << 20, "handle %u", h->handle);
        if (h->handle / 2048 != (h->handle + h->count - 1) / 2048) CHECK(0, "%u lies in two pieces", h->handle);
        for (uint32_t i = 0; i < h->count; i++) {
            const uint64_t was = atomic_exchange(&user[h->handle + i], MINE);
            CHECK(was != MINE && was / 2 <= done, "entry %u: %lu, %lu have ended", h->handle + i, was, done);
        }
    }
    for (struct entries *h = have; h < have + HAVE; h++) if (h->handle) {
        for (uint32_t i = 0; i < h->count; i++) atomic_store(&user[h->handle + i], 2 * atomic_load(&given));
        g57m_give_entries(&device, h->handle, h->count);
    }
    free(have);
    return NULL;
}
static void tables(void) {
    const struct mali_tables *const names = g57m_tables(&device);
    const struct mali_tables first = *names;
    const struct mali_texture t = {0};
    const struct mali_view one = {.levels = 1}, buffer = {.levels = 1, .texels = 12345};
    CHECK(names->textures == 1 << 20 && names->samplers == 4096 && names->texels, "the table has its full size at once");
    for (uint32_t i = 0; i < 32; i++) CHECK(!entry(i)[0] && !entry(i)[3] && !texels(i), "nil is empty");
    CHECK(!g57m_describe(&device, &t, &one, false, 0, (struct mali_ptr){0}), "what the hardware can't");
    const uint32_t h = g57m_describe(&device, &t, &buffer, true, 4096, (struct mali_ptr){0});
    CHECK(h && texels(h) == 12345 && texels(h + 1) == 12345 && !texels(h + 2), "texels");
    atomic_fetch_add(&given, 1); /* something runs */
    g57m_give_entries(&device, h, 2);
    CHECK(entry(h)[0] == 4096 && texels(h) == 12345, "still there while it may be read");
    atomic_store(&ended, atomic_load(&given));
    struct g57m_piece p;
    g57m_take(&device, G57M_TABLES, 64, 64, &p), g57m_give(&device, &p);
    CHECK(!entry(h)[0] && !entry(h + 1)[0] && !texels(h) && !texels(h + 1), "empty afterwards");
    tables_work(&(struct worker){3, 400000, false});
    atomic_store(&ended, atomic_load(&given));
    g57m_take(&device, G57M_TABLES, 64, 64, &p), g57m_give(&device, &p);
    /* All of it. With 7 entries for each, some at the end of each piece are left over */
    uint32_t count = 0, last = 0;
    const struct mali_view six = {.levels = 6};
    uint32_t *const all = malloc(200000 * 4);
    for (uint32_t i; (i = g57m_describe(&device, &t, &six, true, 99, (struct mali_ptr){0})); all[count++] = i) last = i > last ? i : last;
    CHECK(count == 292 * 512 - 4, "%u views of 7", count); /* 2048 / 7 = 292, and the first 32 entries cost 4 of them */
    CHECK(last / 2048 == 511 && entry(last + 6)[0] == 99 + 6, "up to the last piece");
    uint32_t singles = 0;
    while (g57m_describe(&device, &t, &one, false, 77, (struct mali_ptr){0})) singles++;
    CHECK(singles == (1 << 20) - 32 - 7 * count, "%u single ones", singles);
    CHECK(!memcmp(&first, names, sizeof(first)), "the names never change");
    atomic_fetch_add(&given, 1);
    g57m_give_entries(&device, all[1000], 7);
    CHECK(!g57m_describe(&device, &t, &one, false, 5, (struct mali_ptr){0}), "full, and nothing has ended");
    atomic_store(&ended, atomic_load(&given));
    g57m_take(&device, G57M_TABLES, 64, 64, &p), g57m_give(&device, &p);
    CHECK(g57m_describe(&device, &t, &six, true, 5, (struct mali_ptr){0}) == all[1000], "the place that came back");
    free(all);
}
static void samplers(void) {
    struct mali_sampler s = {.lod_max = 1000};
    struct g57m_sampler *const a = g57m_sampler_make(&device, &s), *const b = g57m_sampler_make(&device, &s);
    CHECK(a && b && a->handle == b->handle && a->handle >> 24 == MALI_TABLE_SAMPLER && a->handle & 0xffffff, "the same one twice");
    s.address[0] = 2;
    struct g57m_sampler *const c = g57m_sampler_make(&device, &s);
    CHECK(c && c->handle != a->handle, "another one");
    const uint32_t clamped = g57m_sampler_clamped(c, 1, 2);
    CHECK(clamped && clamped != c->handle && clamped == g57m_sampler_clamped(c, 1, 2) && c->handle == g57m_sampler_clamped(c, 0, 1000) && !g57m_sampler_clamped(c, __builtin_nanf(""), 1), "other limits");
    s.lod_min = 1, s.lod_max = 2;
    struct g57m_sampler *const e = g57m_sampler_make(&device, &s);
    CHECK(e->handle == clamped, "made before for another one");
    const uint32_t old = a->handle;
    atomic_fetch_add(&given, 1);
    g57m_drop(a);
    CHECK(entry(old)[1], "still b's");
    g57m_drop(b), g57m_drop(c), g57m_drop(e);
    struct g57m_sampler *all[4200];
    uint32_t n = 0;
    for (struct mali_sampler x = {.address = {3}}; x.lod_min++, (all[n] = g57m_sampler_make(&device, &x)); n++)
        for (uint32_t i = n > 4 ? n - 4 : 0; i < n; i++) CHECK(all[i]->handle != all[n]->handle && all[n]->handle != old, "a place twice");
    CHECK(n == 4095 - 3, "%u samplers while the first 3 may still be read", n);
    atomic_store(&ended, atomic_load(&given));
    struct g57m_piece p;
    g57m_take(&device, G57M_TABLES, 64, 64, &p), g57m_give(&device, &p);
    for (struct mali_sampler x = {.address = {4}}; x.lod_min++, (all[n] = g57m_sampler_make(&device, &x)); n++) {}
    CHECK(n == 4095, "%u samplers", n);
    while (n--) g57m_drop(all[n]);
}

static void *surface_work(void *of) {
    struct worker w = *(struct worker *)of;
    for (uint32_t n = 0; n < 3000; n++) {
        const uint32_t id = 20 + next(&w.seed) % 3;
        struct g57m_resource *const a = g57m_take_surface(&device, id, 65536, next(&w.seed) % 2), *const b = g57m_take_surface(&device, id, 65536, next(&w.seed) % 2);
        CHECK(a && b && a->root == b->root && a->surface == id, "two roots for a surface");
        g57m_drop(a), g57m_drop(b);
        if (n % 64 == 0) atomic_store(&ended, atomic_load(&given));
    }
    return NULL;
}
static void with_threads(void *(*f)(void *), uint32_t steps) {
    pthread_t t[4];
    struct worker w[4];
    for (unsigned i = 0; i < 4; i++) w[i] = (struct worker){17 * i + 5, steps, true}, pthread_create(&t[i], NULL, f, &w[i]);
    for (unsigned i = 0; i < 4; i++) pthread_join(t[i], NULL);
}

/* However often the kernel says 'not yet': the addresses don't run out */
static void again_and_again(void) {
    struct g57m_piece p;
    const uint32_t before = busy;
    bool all = true;
    for (unsigned i = 0; i < 2000 && all; i++) if ((all = g57m_take(&device, G57M_CODE, 10 << 20, 1, &p))) g57m_give_now(&device, &p);
    CHECK(all && busy > before + 1000, "no address after %u times 'not yet'", busy - before);
}

int main(int argc, char **argv) {
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
    const uint32_t steps = 250000;
#else
    const uint32_t steps = 1000000;
#endif
    pages = calloc(PAGES, sizeof(*pages)), user = calloc(1 << 20, sizeof(*user));
    bits();
    for (unsigned round = 0; round < 2; round++) { /* the usual map, and all behind an address */
        memset(pages, 0, PAGES * sizeof(*pages)), memset((void *)user, 0, sizeof(*user) << 20);
        atomic_store(&given, 1), atomic_store(&ended, 0), slow = AT_ONCE;
        CHECK(g57m_memory_open(&device, round ? 1ull << 41 : 0), "open");
        const uint32_t little = objects;
        CHECK(bytes_now < 512 << 10 && little < 8, "%lu bytes for an idle device", bytes_now);
        large(), slow = STUBBORN, again_and_again(), slow = AT_TIMES;
        CHECK(g57m_memory_used(&device) <= bytes_now, "what is used");
        imports_and_surfaces();
        work(&(struct worker){1, steps, false});
        atomic_store(&ended, atomic_load(&given));
        struct g57m_piece p;
        for (unsigned i = 0; i < G57M_PLACES; i++) g57m_take(&device, i, 64, 64, &p), g57m_give_now(&device, &p);
        CHECK(objects <= little + G57M_PLACES, "%u objects are left of an idle program, and %u were there", objects, little);
        with_threads(work, steps / 8);
        atomic_store(&ended, atomic_load(&given));
        with_threads(surface_work, 0);
        if (!round) with_threads(tables_work, steps / 8), atomic_store(&ended, atomic_load(&given)), samplers(), tables();
        for (uint32_t i = 1; round && i <= last_object; i++) CHECK(object[i].state != 1 || object[i].from >= 1ull << 41, "below the beginning");
        g57m_memory_close(&device);
        CHECK(!objects, "%u objects are left", objects);
    }
    CHECK(busy, "the kernel was never slow");
    free(pages), free((void *)user);
    return check_end("memory and tables");
}
