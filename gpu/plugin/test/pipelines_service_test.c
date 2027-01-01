/* SPDX-License-Identifier: MIT */
/* The compiler's service and its cache on disk (gpu/native/mali_service.c, mali_cache.c): equal requests are compiled once, who waits comes first, what is on disk
 * is the same as what was compiled, and a damaged, foreign or half file is never used. Its plants: pipelines_plants.txt */
#include "mali_builtin.h"
#include "mali_cache.c" /* for its struct head and hash: files that are wrong, but have the right hash */

#include <pthread.h>
#include <sys/wait.h>

#include "check.h"
#include "compiler/glsl_types.h"
#include "mali_air_nir.h"
#include "mali_guard.h"
#include "nir_builder.h"
#include "pipelines_air.h"

static struct air air;
static char folder[200];
static const uint8_t BUILD[32] = {1, 2, 3};
static struct mali_request kernel(uint16_t threads) { /* each number is a request of its own */
    return (struct mali_request){.kernel = {air.data, air.size, "groups_if"}, .max_threads = threads};
}
static struct mali_service_counts counts(struct mali_service *s) { struct mali_service_counts c; mali_service_counted(s, &c); return c; }
static bool same(const struct mali_binary *a, const struct mali_binary *b) {
    if (!a || !b || a->functions != b->functions || a->max_threads != b->max_threads || a->plain_threads != b->plain_threads) return false;
    for (unsigned i = 0; i < a->functions; i++) {
        const struct mali_function *const x = &a->function[i], *const y = &b->function[i];
        if (x->code.size != y->code.size || memcmp(x->code.data, y->code.data, x->code.size) || memcmp(&x->info, &y->info, sizeof(x->info)) || memcmp(&x->bindings, &y->bindings, sizeof(x->bindings)) ||
            memcmp(&x->air, &y->air, sizeof(x->air)) || x->threadgroup_bytes != y->threadgroup_bytes) return false;
    }
    return true;
}
static unsigned files(const char *begin) { /* in the folder */
    unsigned n = 0;
    DIR *d = opendir(folder);
    for (struct dirent *e; d && (e = readdir(d));) n += e->d_name[0] != '.' && !strncmp(e->d_name, begin, strlen(begin));
    if (d) closedir(d);
    return n;
}
static void empty(void) {
    DIR *d = opendir(folder);
    for (struct dirent *e; d && (e = readdir(d));) if (e->d_name[0] != '.') unlinkat(dirfd(d), e->d_name, unlinkat(dirfd(d), e->d_name, 0) ? AT_REMOVEDIR : 0);
    if (d) closedir(d);
}

/* ---- joined, first come, and freed in the middle ---- */

static pthread_barrier_t together;
static void *ask(void *service) {
    const struct mali_request q = kernel(300);
    char err[200] = "";
    pthread_barrier_wait(&together);
    return mali_service_wait(service, &q, err, sizeof(err));
}
static atomic_uint finished, failed;
static void note(void *user, struct mali_binary *b, const char *error) {
    atomic_fetch_add(b ? &finished : &failed, 1);
    if (!b) CHECK(error && error[0]);
    if (user) *(struct mali_binary **)user = b; else mali_binary_release(b);
}
static void service_alone(void) {
    struct mali_service *s = mali_service_make(NULL, BUILD);
    pthread_t t[20];
    void *got[20];
    pthread_barrier_init(&together, NULL, 20);
    for (int i = 0; i < 20; i++) pthread_create(&t[i], NULL, ask, s);
    for (int i = 0; i < 20; i++) pthread_join(t[i], &got[i]);
    struct mali_service_counts c = counts(s);
    CHECK(c.asked == 20 && c.compiled + c.joined == 20 && c.compiled <= 2 && !c.from_disk, "%d compiled, %d joined", (int)c.compiled, (int)c.joined);
    for (int i = 0; i < 20; i++) CHECK(same(got[0], got[i]));
    CHECK(((struct mali_binary *)got[0])->max_threads == 300 && ((struct mali_binary *)got[0])->functions == 1);
    for (int i = 0; i < 20; i++) mali_binary_release(got[i]);

    /* the request may change as soon as the call is back; who waits doesn't wait for all that came before */
    for (int i = 1; i <= 16; i++) {
        void *copy = malloc(air.size);
        memcpy(copy, air.data, air.size);
        struct mali_request q = kernel(i);
        q.kernel.air = copy;
        mali_service_start(s, &q, note, NULL);
        memset(copy, 0xee, air.size), free(copy), memset(&q, 0xee, sizeof(q));
    }
    const struct mali_request last = kernel(16);
    char err[200] = "";
    struct mali_binary *b = mali_service_wait(s, &last, err, sizeof(err));
    const unsigned before = atomic_load(&finished);
    CHECK(b && b->max_threads == 16, "%s", err);
    CHECK(before <= 6, "%u others came first", before);
    mali_binary_release(b);
    const uint64_t from = counts(s).compiled;
    for (uint64_t n = from; n < from + 5;) n = counts(s).compiled, usleep(100); /* read while the threads write them */
    mali_service_free(s);
    CHECK(atomic_load(&finished) == 16 && !atomic_load(&failed), "%u of 16 came", atomic_load(&finished));

    /* refused: with a reason, each time, and nothing of it on disk */
    empty();
    s = mali_service_make(folder, BUILD);
    struct mali_request bad = kernel(1);
    bad.kernel.size = 100;
    for (int i = 0; i < 2; i++) err[0] = 0, CHECK(!mali_service_wait(s, &bad, err, sizeof(err)) && err[0]);
    bad = kernel(2000);
    err[0] = 0, CHECK(!mali_service_wait(s, &bad, err, sizeof(err)) && strstr(err, "2000"), "%s", err);
    CHECK(counts(s).refused == 3);
    mali_service_free(s);
    CHECK(files("") == 0, "%u files", files(""));
}

/* ---- on disk ---- */

static struct mali_binary *once(const uint8_t build[32], uint16_t threads, struct mali_service_counts *c) {
    struct mali_service *s = mali_service_make(folder, build);
    const struct mali_request q = kernel(threads);
    char err[200] = "";
    struct mali_binary *b = mali_service_wait(s, &q, err, sizeof(err));
    CHECK(b, "%s", err);
    *c = counts(s), mali_service_free(s);
    return b;
}
static uint8_t *load(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END), *size = ftell(f), rewind(f);
    uint8_t *d = malloc(*size + 64);
    *size = fread(d, 1, *size, f);
    return fclose(f), d;
}
static void save(const char *path, const void *d, size_t size) { FILE *f = fopen(path, "wb"); fwrite(d, 1, size, f), fclose(f); }
static struct { struct mali_cache *cache; const char *path; uint8_t key[32]; unsigned used, kept, tries; } at;
static void try(const void *data, size_t size) { /* what the cache makes of a file with this in it */
    struct mali_binary b = {0};
    save(at.path, data, size), at.tries++;
    if (mali_cache_read(at.cache, at.key, &b)) at.used++;
    else CHECK(!b.functions && !b.function[0].code.data);
    for (unsigned i = 0; i < b.functions; i++) util_dynarray_fini(&b.function[i].code);
    at.kept += !access(at.path, F_OK);
}
static void disk(void) {
    struct mali_service_counts c;
    empty();
    struct mali_binary *fresh = once(BUILD, 1024, &c);
    CHECK(c.compiled == 1 && files("") == 1 && fresh->functions == 2);
    struct mali_binary *read = once(BUILD, 1024, &c);
    CHECK(c.from_disk == 1 && !c.compiled && same(fresh, read));
    mali_binary_release(read);
    read = once((const uint8_t[32]){9}, 1024, &c);
    CHECK(c.compiled == 1 && files("") == 2, "another build of the driver");
    mali_binary_release(read);

    /* one file, damaged in all ways */
    empty();
    mali_binary_release(once(BUILD, 1024, &c));
    char name[65] = "", path[300];
    DIR *d = opendir(folder);
    for (struct dirent *e; (e = readdir(d));) if (e->d_name[0] != '.') snprintf(name, sizeof(name), "%s", e->d_name);
    closedir(d);
    snprintf(path, sizeof(path), "%s/%s", folder, name);
    uint8_t key[32];
    for (int i = 0; i < 32; i++) { unsigned v; sscanf(name + 2 * i, "%2x", &v), key[i] = v; }
    size_t size;
    uint8_t *const good = load(path, &size), *const data = malloc(size + 64);
    CHECK(good && size > sizeof(struct head) + 2 * sizeof(struct mali_function));
    struct mali_cache *cache = mali_cache_open(folder, 64 << 20);
    CHECK(cache), at.cache = cache, at.path = path, memcpy(at.key, key, 32);
        memcpy(data, good, size);
    try(data, size);
    CHECK(at.used == 1 && at.kept == 1, "the whole file is good"), at.used = at.kept = 0;
    for (size_t i = 0; i < size; i += i < 400 ? 1 : 37) for (int bit = 0; bit < 8; bit += 7) data[i] ^= 1 << bit, try(data, size), data[i] ^= 1 << bit;
    for (size_t n = 0; n < size; n += n < 400 ? 1 : 97) try(data, n);
    memset(data + size, 0, 64), try(data, size + 1), try(data, size + 64);
    CHECK(!at.used, "%u of %u damaged files were used", at.used, at.tries);
    CHECK(!at.kept, "%u of %u damaged files are still there", at.kept, at.tries);
    /* wrong numbers, but with the right hash for them */
    at.used = at.kept = at.tries = 0;
    struct head *const h = (void *)data;
    const uint32_t lies[] = {0, 1, 3, 0x7fffffff, 0xffffffff, MOST_CODE, MOST_CODE + 1};
#define LIE(change) memcpy(data, good, size), (change), hash(h->hash, h, h + 1, size - sizeof(*h)), try(data, size)
    for (unsigned i = 0; i < ARRAY_SIZE(lies); i++) {
        LIE(h->functions = lies[i]), LIE(h->code[0] = lies[i]), LIE(h->code[1] = lies[i]), LIE(h->function_bytes = lies[i]);
        LIE((h->code[0] += lies[i], h->code[1] -= lies[i])); /* the sum is right with 0, 1, 3 and -1: only a question of the hash */
    }
    LIE(h->key[5] ^= 1);
    CHECK(at.used == 4 && at.tries == 36, "%u of %u", at.used, at.tries);
    /* no plain file */
    at.used = at.kept = 0;
    unlink(path), mkdir(path, 0700);
    struct mali_binary b = {0};
    CHECK(!mali_cache_read(cache, key, &b));
    rmdir(path), mkfifo(path, 0600), CHECK(!mali_cache_read(cache, key, &b)), CHECK(access(path, F_OK));
    char other[300];
    snprintf(other, sizeof(other), "%s/other", folder), save(other, good, size), (void)!symlink(other, path);
    CHECK(!mali_cache_read(cache, key, &b)), CHECK(!access(other, F_OK));
    mali_cache_close(cache);
    /* and the service just compiles again */
    memcpy(data, good, size), data[size / 2] ^= 4, save(path, data, size);
    read = once(BUILD, 1024, &c);
    CHECK(c.compiled == 1 && same(fresh, read)), mali_binary_release(read);
    read = once(BUILD, 1024, &c);
    CHECK(c.from_disk == 1 && same(fresh, read)), mali_binary_release(read), mali_binary_release(fresh);

    /* a folder that others can write into, that is a link, that can't be made */
    chmod(folder, 0777), CHECK(!mali_cache_open(folder, 1)), chmod(folder, 0700);
    snprintf(other, sizeof(other), "%s-link", folder), (void)!symlink(folder, other), CHECK(!mali_cache_open(other, 1)), unlink(other);
    CHECK(!mali_cache_open("/does/not/exist", 1) && !mali_cache_open(NULL, 1));
    free(good), free(data);
}

/* ---- several programs, each with threads, write, read and trim the same few entries ---- */

enum { KEYS = 60, MOST = 300000 };
static void make(unsigned k, unsigned turn, struct mali_binary *b, uint8_t key[32]) { /* the same key has always the same code, as in life */
    memset(key, 0, 32), memset(b, 0, sizeof(*b)), key[0] = k, key[1] = 7, (void)turn;
    b->functions = 1 + k % 2, b->max_threads = k + 1;
    for (unsigned i = 0; i < b->functions; i++) {
        util_dynarray_init(&b->function[i].code, NULL);
        uint8_t *const d = util_dynarray_grow_bytes(&b->function[i].code, 1, 100 + 173 * k + i);
        for (unsigned n = 0; n < b->function[i].code.size; n++) d[n] = n * 31 + k * 7 + i;
        b->function[i].threadgroup_bytes = k * 16;
    }
}
static atomic_uint hits;
static void *busy(void *cache) {
    unsigned seed = (unsigned)(uintptr_t)pthread_self() ^ getpid();
    for (int turn = 0; turn < 1500; turn++) {
        struct mali_binary is, b = {0};
        uint8_t key[32];
        const unsigned k = rand_r(&seed) % KEYS;
        make(k, turn, &is, key);
        if (mali_cache_read(cache, key, &b)) CHECK(same(&is, &b)), atomic_fetch_add(&hits, 1);
        else mali_cache_write(cache, key, &is);
        if (turn % 100 == 0) mali_cache_trim(cache);
        for (unsigned i = 0; i < 2; i++) util_dynarray_fini(&is.function[i].code), util_dynarray_fini(&b.function[i].code);
    }
    return NULL;
}
static int crowd(void) {
    struct mali_cache *c = mali_cache_open(folder, MOST);
    pthread_t t[3];
    for (int i = 0; i < 3; i++) pthread_create(&t[i], NULL, busy, c);
    for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
    mali_cache_close(c);
    CHECK(atomic_load(&hits) > 300, "%u", atomic_load(&hits));
    return atomic_load(&checks_failed) != 0;
}
static uint64_t bytes_there(void) {
    uint64_t n = 0;
    DIR *d = opendir(folder);
    struct stat s;
    for (struct dirent *e; (e = readdir(d));) if (e->d_name[0] != '.' && !fstatat(dirfd(d), e->d_name, &s, 0)) n += s.st_size;
    return closedir(d), n;
}
static void age(const char *name, int seconds) {
    DIR *d = opendir(folder);
    utimensat(dirfd(d), name, (const struct timespec[2]){{time(NULL) - seconds}, {time(NULL) - seconds}}, 0), closedir(d);
}
static void crowds(const char *self) {
    empty();
    pid_t p[2];
    for (int i = 0; i < 2; i++) if (!(p[i] = fork())) execl(self, self, "crowd", folder, (char *)NULL), _exit(9);
    for (int i = 0; i < 2; i++) { int s; waitpid(p[i], &s, 0), CHECK(!s, "program %d: %x", i, s); }
    CHECK(!files("new-"), "%u halves are left", files("new-"));

    /* the ones that weren't used for long go first */
    empty();
    struct mali_cache *c = mali_cache_open(folder, MOST);
    CHECK(mali_cache_due(c));
    for (unsigned k = 0; k < KEYS; k++) {
        struct mali_binary b;
        uint8_t key[32];
        char name[65];
        make(k, 0, &b, key), mali_cache_write(c, key, &b), name_of(name, key), age(name, 3 * DAY + 100 * (KEYS - k));
        for (unsigned i = 0; i < 2; i++) util_dynarray_fini(&b.function[i].code);
    }
    struct mali_binary b = {0}, zero;
    uint8_t key[32], none[32];
    make(0, 0, &zero, key);
    CHECK(mali_cache_read(c, key, &b), "the oldest, now used"), util_dynarray_fini(&b.function[0].code), util_dynarray_fini(&zero.function[0].code);
    char path[300];
    snprintf(path, sizeof(path), "%s/new-1-1", folder), save(path, "x", 1), age("new-1-1", 7200), snprintf(path, sizeof(path), "%s/new-1-2", folder), save(path, "x", 1);
    CHECK(bytes_there() > 2 * MOST);
    mali_cache_trim(c);
    CHECK(!mali_cache_due(c) && bytes_there() <= MOST + 1 && bytes_there() > MOST / 2, "%d bytes", (int)bytes_there());
    CHECK(files("new-") == 1, "only the old half goes");
    for (unsigned k = 0; k < KEYS; k += KEYS - 1) { /* 0 was just used, 59 is the newest of the others; 1 is the oldest */
        struct mali_binary x = {0}, is;
        make(k, 0, &is, none), CHECK(mali_cache_read(c, none, &x), "%u", k);
        for (unsigned i = 0; i < 2; i++) util_dynarray_fini(&is.function[i].code), util_dynarray_fini(&x.function[i].code);
    }
    make(1, 0, &b, none);
    for (unsigned i = 0; i < 2; i++) util_dynarray_fini(&b.function[i].code);
    memset(&b, 0, sizeof(b)), CHECK(!mali_cache_read(c, none, &b));
    mali_cache_close(c);
}

/* ---- a compiler that finds a mistake of its own ---- */

static void breaks(void *shader) {
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, mf_nir_options(NULL), "broken");
    *(nir_shader **)shader = b.shader; /* so that the test can free it */
    nir_iadd(&b, nir_imm_int(&b, 1), nir_imm_int64(&b, 1)); /* two widths */
}
static void works(void *done) { *(bool *)done = true; }
__attribute__((weak)) void __lsan_disable(void), __lsan_enable(void);
static void gives_up(void *shader) { /* as Mesa's validation does */
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, mf_nir_options(NULL), "invalid");
    *(nir_shader **)shader = b.shader;
    nir_def *const v = nir_iadd(&b, nir_undef(&b, 1, 32), nir_undef(&b, 1, 32));
    v->bit_size = 16;
    nir_validate_shader(b.shader, "a test, and it is on purpose");
}
static void *in_guard(void *unused) {
    char why[200] = "";
    bool done = false;
    nir_shader *broken = NULL;
    CHECK(!mali_guarded(breaks, &broken, why, sizeof(why)) && strstr(why, "nir_builder"), "%s", why);
    ralloc_free(broken), broken = NULL;
    if (__lsan_disable) __lsan_disable(); /* what a failed compile has allocated is lost: that is known */
    CHECK(!mali_guarded(gives_up, &broken, why, sizeof(why)) && strstr(why, "not valid"), "%s", why);
    if (__lsan_enable) __lsan_enable();
    CHECK(mali_guarded(works, &done, why, sizeof(why)) && done);
    ralloc_free(broken);
    return NULL;
}
static void guarded(void) {
    pthread_t t[4];
    for (unsigned i = 0; i < 4; i++) pthread_create(&t[i], NULL, in_guard, NULL);
    for (unsigned i = 0; i < 4; i++) pthread_join(t[i], NULL);
}

/* What would take minutes is refused at once */
static nir_shader *chain(unsigned length) {
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, mf_nir_options(NULL), "chain");
    b.shader->info.workgroup_size[0] = b.shader->info.workgroup_size[1] = b.shader->info.workgroup_size[2] = 1;
    nir_def *v = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0), *const to = nir_load_push_constant(&b, 1, 64, nir_imm_int(&b, 0), .range = 8);
    for (unsigned i = 0; i < length; i++) v = nir_ixor(&b, nir_imul(&b, v, v), nir_imm_int(&b, (int)i + 1));
    nir_store_global(&b, v, to);
    return b.shader;
}
static void large(void) {
    struct mali_function f;
    char err[200] = "";
    CHECK(mali_builtin_compile(chain(1000), &f, err, sizeof(err)) && f.code.size, "%s", err);
    util_dynarray_fini(&f.code);
    CHECK(!mali_builtin_compile(chain(60000), &f, err, sizeof(err)) && strstr(err, "instructions, which would take"), "%s", err);
    util_dynarray_fini(&f.code);
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "crowd")) return snprintf(folder, sizeof(folder), "%s", argv[2]), crowd();
    char self[300];
    self[readlink("/proc/self/exe", self, sizeof(self) - 1)] = 0;
    snprintf(folder, sizeof(folder), "/tmp/service-XXXXXX");
    if (!mkdtemp(folder)) return perror(folder), 2;
    air = air_of_file("groups");
    service_alone(), disk(), crowds(self), guarded(), large();
    empty(), rmdir(folder), free(air.data);
    return check_end("service and cache");
}
