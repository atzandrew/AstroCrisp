/* replay [-v] [-p PART/PARTS] FILE...: does the jobs of recordings (record.c) again with the driver it is built with, each in a process of
 * its own, and compares all the memory that each one could reach with what it was after the job then. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "format.h"
#include "panfrost_bo.h"

struct entry { struct rec_id id; struct rec_in in; };
struct table { struct entry *e; size_t count, room; };
static struct table blobs, pipes;
static bool verbose;

static void add(struct table *t, struct rec_id id, struct rec_in in) {
    if (t->count == t->room && !(t->e = realloc(t->e, (t->room = t->room ? t->room * 2 : 1024) * sizeof(*t->e)))) abort();
    t->e[t->count++] = (struct entry){id, in};
}
static int by_id(const void *x, const void *y) {
    const struct rec_id *a = &((const struct entry *)x)->id, *b = &((const struct entry *)y)->id;
    return a->a != b->a ? (a->a < b->a ? -1 : 1) : a->b != b->b ? (a->b < b->b ? -1 : 1) : 0;
}
static bool find(const struct table *t, struct rec_id id, struct rec_in *in) {
    const struct entry key = {.id = id}, *e = bsearch(&key, t->e, t->count, sizeof(*t->e), by_id);
    if (e) *in = e->in;
    return e != NULL;
}
static void *blob(struct rec_id id, uint64_t *size) {
    struct rec_in in;
    if (rec_none(id)) { *size = 0; return NULL; }
    if (!find(&blobs, id, &in)) { puts("a blob is missing"); exit(3); }
    *size = get_u64(&in);
    void *p = calloc(1, *size + 1);
    if (!p) { puts("no memory"); exit(3); }
    get_sparse(&in, p, *size);
    if (in.failed) { puts("a blob is damaged"); exit(3); }
    return p;
}
static void *structure(struct rec_in *in, size_t size) {
    if (!get_u32(in)) return NULL;
    void *p = calloc(1, size);
    get_sparse(in, p, size);
    return p;
}
static struct mfrp_linked_function *linked(struct rec_in *in, unsigned *n) {
    struct mfrp_linked_function *f = calloc((*n = get_u32(in)) + 1u, sizeof(*f));
    for (unsigned i = 0; i < *n && !in->failed; i++) f[i].name = get_text(in), f[i].bitcode = blob(get_id(in), &f[i].size);
    return f;
}
static void *make(struct rec_id id, bool render) {
    static struct { struct rec_id id; void *p; } made[256];
    static unsigned count;
    for (unsigned i = 0; i < count; i++) if (rec_same(made[i].id, id)) return made[i].p;
    struct rec_in in;
    char err[1024] = "";
    void *p;
    unsigned n;
    if (!find(&pipes, id, &in)) { puts("a pipeline is missing"); exit(3); }
    if (get_u32(&in) != render) { puts("the wrong kind of pipeline"); exit(3); }
    if (!render) {
        uint64_t size;
        char *name = get_text(&in);
        void *code = blob(get_id(&in), &size), *constants = structure(&in, sizeof(struct mf_air_constants));
        struct mfrp_linked_function *l = linked(&in, &n);
        void *input = structure(&in, sizeof(struct mf_air_stage_input));
        p = mfcs_pipeline_create_with_input(code, size, name, constants, n ? l : NULL, n, input, err, sizeof(err));
        if (verbose) printf(" %s", name);
    } else {
        struct mfrp_pipeline_desc *d = structure(&in, sizeof(*d));
        if (!d) exit(3);
        d->vs_name = get_text(&in), d->vs_bitcode = blob(get_id(&in), &d->vs_size), d->fs_name = get_text(&in), d->fs_bitcode = blob(get_id(&in), &d->fs_size);
        if (!d->fs_bitcode) d->fs_name = NULL;
        d->vs_linked = linked(&in, &d->vs_linked_count), d->fs_linked = linked(&in, &d->fs_linked_count);
        d->vs_constants = structure(&in, sizeof(struct mfcs_constants)), d->fs_constants = structure(&in, sizeof(struct mfcs_constants));
        p = mfrp_pipeline_create(d, err, sizeof(err));
        if (verbose) printf(" %s+%s", d->vs_name, d->fs_name ? d->fs_name : "");
    }
    if (!p) { printf("pipeline: %s\n", err); exit(4); }
    if (count < 256) made[count].id = id, made[count++].p = p;
    return p;
}

enum { MAX_MEMORY = 512 };
static struct { uint32_t handle; uint8_t *at; } memory[MAX_MEMORY];
static uint32_t memories;
static uint32_t real(uint32_t place) { if (place > memories) { puts("a handle is out of range"); exit(3); } return place ? memory[place - 1].handle : 0; }
static void bind_buffers(struct rec_in *in, struct mfcs_buffer *b) {
    for (unsigned i = 0; i < MFCS_MAX_BUFFERS; i++, b++) if (b->bytes) b->bytes = get(in, b->bytes_len); else b->handle = real(b->handle);
}

static int run(struct rec_in in) {
    struct range { uint32_t memory; uint64_t from, to; struct rec_id before, after; } *range = NULL;
    unsigned ranges = 0;
    const uint32_t number = get_u32(&in), pass = get_u32(&in);
    get_id(&in);
    const uint32_t was_ok = get_u32(&in);
    char err[1024] = "";
    if (!mfcs_init(0)) { puts("no GPU"); return 3; }
    memories = get_u32(&in);
    if (memories > MAX_MEMORY) return 3;
    for (uint32_t i = 0; i < memories; i++) {
        const uint64_t then = get_u64(&in);
        const uint32_t n = get_u32(&in);
        uint64_t size = then && then <= 64 << 20 ? then : 4096; /* of a larger one there is only what the job can reach */
        for (uint32_t k = 0; k < n && !in.failed; k++) {
            struct range r = {.memory = i, .from = get_u64(&in), .to = get_u64(&in)};
            r.before = get_id(&in), r.after = get_id(&in);
            if (!(ranges & 63) && !(range = realloc(range, (ranges + 64) * sizeof(*range)))) return 3;
            range[ranges++] = r;
            if (r.to > size) size = r.to;
        }
        void *p;
        if (!(memory[i].handle = bo_new(size, &p))) { printf("unit %u: no memory of %llu bytes\n", number, (unsigned long long)size); return 3; }
        memory[i].at = p;
    }
    for (unsigned i = 0; i < ranges; i++) {
        uint64_t size;
        void *p = blob(range[i].before, &size);
        memcpy(memory[range[i].memory].at + range[i].from, p, size), free(p);
    }
    const uint32_t entries = get_u32(&in);
    const uint64_t *counts = get(&in, entries * 8ull);
    uint64_t *now = calloc(entries + 1u, 8);
    int ok;
    struct timespec a, z;
    if (!pass) {
        struct mfcs_pipeline *p = make(get_id(&in), false);
        uint32_t groups[3], threads[3], grid[3] = {0};
        for (int i = 0; i < 3; i++) groups[i] = get_u32(&in);
        for (int i = 0; i < 3; i++) threads[i] = get_u32(&in);
        const uint32_t bounded = get_u32(&in);
        for (int i = 0; bounded && i < 3; i++) grid[i] = get_u32(&in);
        struct mfcs_bindings *b = calloc(1, sizeof(*b));
        get_sparse(&in, b, sizeof(*b)), bind_buffers(&in, b->buffers);
        for (unsigned i = 0; i < MFCS_MAX_TEXTURES; i++) b->textures[i].handle = real(b->textures[i].handle);
        if (in.failed) { puts("the unit is damaged"); return 3; }
        if (verbose) printf(" %ux%ux%u of %ux%ux%u\n", groups[0], groups[1], groups[2], threads[0], threads[1], threads[2]);
        clock_gettime(CLOCK_MONOTONIC, &a);
        ok = mfcs_dispatch(p, b, groups, threads, bounded ? grid : NULL, err, sizeof(err));
    } else {
        struct mfrp_pass_desc *d = calloc(1, sizeof(*d));
        get_sparse(&in, d, sizeof(*d));
        for (unsigned i = 0; i < MFRP_MAX_RTS + 2; i++) {
            struct mfrp_attachment *t = i < MFRP_MAX_RTS ? &d->color[i] : i == MFRP_MAX_RTS ? &d->depth : &d->stencil;
            t->handle = real(t->handle), t->resolve_handle = real(t->resolve_handle);
        }
        struct mfrp_pass *p = mfrp_pass_begin(d, err, sizeof(err));
        ok = p != NULL;
        unsigned draws = 0;
        for (uint32_t what; ok && !in.failed && (what = get_u32(&in), 1);) {
            const uint32_t x = get_u32(&in), y = get_u32(&in), w = get_u32(&in);
            if (what == STEP_END) break;
            else if (what == STEP_COUNT) ok = mfrp_pass_count(p, x);
            else if (what == STEP_BARRIER) ok = mfrp_pass_barrier(p, err, sizeof(err));
            else if (what == STEP_COLOR_STORE) ok = mfrp_pass_set_color_store(p, x, (uint8_t)y, (uint8_t)w, err, sizeof(err));
            else if (what == STEP_ZS_STORE) ok = mfrp_pass_set_zs_store(p, (uint8_t)x, (uint8_t)y);
            else if (what == STEP_DEPTH_RESOLVE) mfrp_pass_set_depth_resolve(p, (uint8_t)x);
            else if (what == STEP_DRAW) {
                struct mfrp_pipeline *pipeline = make(get_id(&in), true);
                struct mfrp_draw dr;
                struct mfrp_draw_state *s = calloc(1, sizeof(*s));
                memset(&dr, 0, sizeof(dr)), get_sparse(&in, &dr, sizeof(dr)), get_sparse(&in, s, sizeof(*s));
                if (in.failed) break;
                bind_buffers(&in, s->vs.buffers), bind_buffers(&in, s->fs.buffers);
                for (unsigned i = 0; i < MFCS_MAX_TEXTURES; i++) s->vs.textures[i].handle = real(s->vs.textures[i].handle), s->fs.textures[i].handle = real(s->fs.textures[i].handle);
                s->pipeline = pipeline, dr.index.handle = real(dr.index.handle);
                ok = mfrp_draw(p, s, &dr, err, sizeof(err)), draws++;
                free(s);
            } else in.failed = 1;
        }
        if (in.failed) { puts("the unit is damaged"); return 3; }
        if (verbose) printf(" %u draws\n", draws);
        clock_gettime(CLOCK_MONOTONIC, &a);
        if (ok) { if (entries) mfrp_pass_counts(p, now, entries); ok = mfrp_pass_end(p, NULL, err, sizeof(err)); }
    }
    for (uint32_t i = 0; i < memories; i++) mfrp_wait_resource(memory[i].handle);
    clock_gettime(CLOCK_MONOTONIC, &z);
    if (!!ok != !!was_ok) { printf("unit %u: %s now: %s\n", number, ok ? "works" : "fails", err); return 1; }
    int wrong = 0;
    for (uint32_t i = 0; i < entries; i++) if (now[i] != counts[i]) printf("unit %u: count %u is %llu, was %llu\n", number, i, (unsigned long long)now[i], (unsigned long long)counts[i]), wrong = 1;
    for (unsigned i = 0; i < ranges; i++) {
        const struct range *r = &range[i];
        uint64_t size, bad = 0, first = 0;
        unsigned worst = 0;
        uint8_t *want = blob(r->after, &size), *got = malloc(size + 1);
        memcpy(got, memory[r->memory].at + r->from, size);
        if (memcmp(want, got, size))
            for (uint64_t k = 0; k < size; k++) {
                if (want[k] == got[k]) continue;
                const unsigned off = want[k] > got[k] ? want[k] - got[k] : got[k] - want[k];
                if (!bad++) first = k;
                if (off > worst) worst = off;
            }
        if (bad) {
            wrong = 1;
            uint64_t s2;
            uint8_t *was = blob(r->before, &s2);
            printf("unit %u, %s: memory %u: %llu of %llu bytes differ, worst by %u, first at %#llx: %02x, was %02x (%02x before the job)\n", number, pass ? "pass" : "dispatch", r->memory, (unsigned long long)bad,
                   (unsigned long long)size, worst, (unsigned long long)(r->from + first), got[first], want[first], was[first]);
        }
        free(want), free(got);
    }
    bool changes = entries != 0;
    for (unsigned i = 0; i < ranges; i++) changes |= !rec_same(range[i].before, range[i].after);
    if (verbose) printf("unit %u, %s: %s%s, %.2f ms\n", number, pass ? "pass" : "dispatch", wrong ? "DIFFERS" : "the same", changes ? "" : " (it changes nothing)", (double)(z.tv_sec - a.tv_sec) * 1e3 + (double)(z.tv_nsec - a.tv_nsec) / 1e6);
    return wrong;
}

int main(int argc, char **argv) {
    unsigned part = 0, parts = 1, all = 0, differ = 0, refused = 0, other = 0, only = UINT32_MAX;
    for (int o; (o = getopt(argc, argv, "vp:u:")) != -1;) {
        if (o == 'v') verbose = true;
        else if (o == 'u') only = (unsigned)atoi(optarg);
        else if (o != 'p' || sscanf(optarg, "%u/%u", &part, &parts) != 2 || !parts) return 2;
    }
    for (int f = optind; f < argc; f++) {
        const int fd = open(argv[f], O_RDONLY);
        struct stat st;
        if (fd < 0 || fstat(fd, &st)) { perror(argv[f]); return 2; }
        const uint8_t *data = st.st_size ? mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0) : NULL;
        if (!data || data == MAP_FAILED) { perror(argv[f]); return 2; }
        struct rec_in in = {data, data + st.st_size, 0};
        struct table units = {0};
        blobs.count = pipes.count = 0;
        while ((size_t)(in.end - in.at) >= sizeof(struct rec_header)) {
            const struct rec_header *h = get(&in, sizeof(*h));
            if (h->length > (uint64_t)(in.end - in.at)) break; /* the program ended while it wrote */
            struct rec_in r = {in.at, in.at + h->length, 0};
            in.at += h->length;
            if (h->tag == REC_HEAD) {
                const struct rec_sizes *then = get(&r, sizeof(*then)), here = rec_sizes();
                if (!then || memcmp(then, &here, sizeof(here))) { printf("%s was made with another mfcs.h\n", argv[f]); return 2; }
            } else if (h->tag == REC_BLOB || h->tag == REC_PIPE) { const struct rec_id id = get_id(&r); add(h->tag == REC_BLOB ? &blobs : &pipes, id, r); }
            else if (h->tag == REC_UNIT) add(&units, (struct rec_id){0, 0}, r);
        }
        qsort(blobs.e, blobs.count, sizeof(*blobs.e), by_id), qsort(pipes.e, pipes.count, sizeof(*pipes.e), by_id);
        for (size_t i = 0; i < units.count; i++) {
            if (i % parts != part || (only != UINT32_MAX && i != only)) continue;
            all++, fflush(stdout);
            const pid_t p = fork();
            if (!p) { alarm(30); const int s = run(units.e[i].in); fflush(stdout); exit(s); }
            int s = 0;
            waitpid(p, &s, 0);
            if (s) printf("%s, unit %zu: %s %d\n", argv[f], i, WIFSIGNALED(s) ? "ended by signal" : "status", WIFSIGNALED(s) ? WTERMSIG(s) : WEXITSTATUS(s));
            if (WIFEXITED(s) && WEXITSTATUS(s) == 1) differ++;
            else if (WIFEXITED(s) && WEXITSTATUS(s) == 70) refused++;
            else if (s) other++;
        }
        free(units.e);
    }
    printf("%u jobs: %u the same, %u differ, %u refused by the job check, %u did not run\n", all, all - differ - refused - other, differ, refused, other);
    return differ || refused || other;
}
