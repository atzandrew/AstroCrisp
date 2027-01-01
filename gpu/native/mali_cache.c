/* SPDX-License-Identifier: MIT */
#include "mali_cache.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "util/mesa-blake3.h"

enum { MOST_ENTRY = 32 << 20, MOST_CODE = 15 << 20, DAY = 24 * 3600 };
static const char MAGIC[] = "G57CODE1";

struct mali_cache {
    int folder;
    uint64_t most;
    _Atomic uint64_t written; /* since the last trim */
    _Atomic bool due;
    _Atomic uint32_t number;
};
/* An entry: this, then for each function struct mali_function as it is in memory, then the code of both. That is the same for all programs only
 * because the driver's build is in the key */
struct head {
    char magic[8];
    uint8_t key[32], hash[32]; /* of all that comes behind it */
    uint32_t function_bytes, functions, code[2];
    uint16_t max_threads, plain_threads;
    uint32_t zero;
};
enum { HASHED = offsetof(struct head, function_bytes) };

static void hash(uint8_t to[32], const struct head *h, const void *rest, size_t size) {
    struct mesa_blake3 b;
    _mesa_blake3_init(&b);
    _mesa_blake3_update(&b, (const uint8_t *)h + HASHED, sizeof(*h) - HASHED);
    _mesa_blake3_update(&b, rest, size);
    _mesa_blake3_final(&b, to);
}
static void name_of(char to[65], const uint8_t key[32]) { for (unsigned i = 0; i < 32; i++) snprintf(to + 2 * i, 3, "%02x", key[i]); }
static bool all(int file, void *data, size_t size, bool write_) {
    for (uint8_t *at = data; size;) {
        const ssize_t n = write_ ? write(file, at, size) : read(file, at, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        at += n, size -= n;
    }
    return true;
}

struct mali_cache *mali_cache_open(const char *folder, uint64_t most) {
    struct stat s;
    if (!folder || (mkdir(folder, 0700) && errno != EEXIST)) return NULL;
    const int f = open(folder, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (f < 0) return NULL;
    struct mali_cache *const c = !fstat(f, &s) && s.st_uid == geteuid() && !(s.st_mode & 022) ? calloc(1, sizeof(*c)) : NULL;
    if (!c) return close(f), NULL;
    c->folder = f, c->most = most, c->due = true;
    return c;
}
void mali_cache_close(struct mali_cache *c) {
    if (c) close(c->folder), free(c);
}

/* Everything that the file says about sizes is checked before it is used, and the hash before anything else is */
static bool parse(const uint8_t *data, size_t size, const uint8_t key[32], struct mali_binary *to) {
    const struct head *const h = (const void *)data;
    uint8_t is[32];
    if (size < sizeof(*h) || memcmp(h->magic, MAGIC, 8) || memcmp(h->key, key, 32) || h->function_bytes != sizeof(struct mali_function) || h->functions < 1 || h->functions > 2 ||
        h->code[0] > MOST_CODE || h->code[1] > MOST_CODE || (h->functions == 1 && h->code[1])) return false;
    if (size != sizeof(*h) + (size_t)h->functions * h->function_bytes + h->code[0] + h->code[1]) return false;
    hash(is, h, h + 1, size - sizeof(*h));
    if (memcmp(is, h->hash, 32)) return false;
    const uint8_t *function = data + sizeof(*h), *code = function + (size_t)h->functions * h->function_bytes;
    for (unsigned i = 0; i < h->functions; i++, function += h->function_bytes) {
        struct mali_function *const f = &to->function[i];
        memcpy(f, function, sizeof(*f));
        util_dynarray_init(&f->code, NULL);
        to->functions = i + 1;
        if (!h->code[i]) continue;
        void *const room = util_dynarray_grow_bytes(&f->code, 1, h->code[i]);
        if (!room) return false;
        memcpy(room, code, h->code[i]), code += h->code[i];
    }
    to->max_threads = h->max_threads, to->plain_threads = h->plain_threads;
    return true;
}
bool mali_cache_read(struct mali_cache *c, const uint8_t key[32], struct mali_binary *to) {
    char name[65];
    struct stat s;
    name_of(name, key);
    const int f = openat(c->folder, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (f < 0) {
        if (errno == ELOOP) unlinkat(c->folder, name, 0);
        return false;
    }
    bool good = !fstat(f, &s) && S_ISREG(s.st_mode) && s.st_uid == geteuid() && s.st_size > 0 && s.st_size <= MOST_ENTRY;
    void *const data = good ? malloc(s.st_size) : NULL; /* not mapped: somebody could make the file shorter */
    if (good && !data) return close(f), false;
    good = good && all(f, data, s.st_size, false) && parse(data, s.st_size, key, to);
    if (!good) {
        for (unsigned i = 0; i < to->functions; i++) util_dynarray_fini(&to->function[i].code);
        memset(to, 0, sizeof(*to));
        unlinkat(c->folder, name, 0);
    } else if (time(NULL) - s.st_mtime > DAY) futimens(f, NULL); /* used: trim looks at the time */
    return close(f), free(data), good;
}
void mali_cache_write(struct mali_cache *c, const uint8_t key[32], const struct mali_binary *b) {
    struct head h = {.function_bytes = sizeof(struct mali_function), .functions = b->functions, .max_threads = b->max_threads, .plain_threads = b->plain_threads};
    memcpy(h.magic, MAGIC, 8), memcpy(h.key, key, 32);
    size_t size = (size_t)b->functions * h.function_bytes;
    for (unsigned i = 0; i < b->functions; i++) {
        if (b->function[i].code.size > MOST_CODE) return;
        size += h.code[i] = b->function[i].code.size;
    }
    uint8_t *const data = malloc(size), *at = data;
    if (!data) return;
    for (unsigned i = 0; i < b->functions; i++, at += h.function_bytes) {
        memcpy(at, &b->function[i], h.function_bytes);
        memset(at + offsetof(struct mali_function, code), 0, sizeof(struct util_dynarray)); /* addresses of this program */
    }
    for (unsigned i = 0; i < b->functions; i++) if (h.code[i]) memcpy(at, b->function[i].code.data, h.code[i]), at += h.code[i];
    hash(h.hash, &h, data, size);

    char name[65], temporary[48];
    name_of(name, key);
    snprintf(temporary, sizeof(temporary), "new-%ld-%u", (long)getpid(), atomic_fetch_add(&c->number, 1));
    unlinkat(c->folder, temporary, 0); /* of a program with this number that ended in the middle */
    const int f = openat(c->folder, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (f >= 0) {
        bool good = all(f, &h, sizeof(h), true) && all(f, data, size, true);
        good = !close(f) && good && !renameat(c->folder, temporary, c->folder, name); /* so that nobody sees a half */
        if (!good) unlinkat(c->folder, temporary, 0);
        else if (atomic_fetch_add(&c->written, size + sizeof(h)) + size > c->most / 4) c->due = true;
    }
    free(data);
}

bool mali_cache_due(struct mali_cache *c) { return c && c->due; }
struct entry { char name[65]; uint64_t size; int64_t time; };
static int newest(const void *a, const void *b) { const int64_t x = ((const struct entry *)a)->time, y = ((const struct entry *)b)->time; return (x < y) - (x > y); }
void mali_cache_trim(struct mali_cache *c) {
    c->due = false, c->written = 0;
    const int f = openat(c->folder, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *const d = f >= 0 ? fdopendir(f) : NULL;
    if (!d) { if (f >= 0) close(f); return; }
    struct entry *e = NULL;
    size_t n = 0, room = 0;
    const time_t now = time(NULL);
    for (struct dirent *i; (i = readdir(d));) {
        struct stat s;
        if (i->d_name[0] == '.' || fstatat(c->folder, i->d_name, &s, AT_SYMLINK_NOFOLLOW) || !S_ISREG(s.st_mode)) continue;
        if (!strncmp(i->d_name, "new-", 4)) { /* left behind */
            if (now - s.st_mtime > 3600) unlinkat(c->folder, i->d_name, 0);
            continue;
        }
        if (strlen(i->d_name) != 64) continue; /* not ours */
        if (n == room) {
            struct entry *const more = realloc(e, (room = room ? 2 * room : 256) * sizeof(*e));
            if (!more) break;
            e = more;
        }
        e[n] = (struct entry){.size = s.st_size, .time = s.st_mtime}, strcpy(e[n++].name, i->d_name);
    }
    closedir(d);
    if (n) qsort(e, n, sizeof(*e), newest);
    uint64_t sum = 0;
    for (size_t i = 0; i < n; i++) if ((sum += e[i].size) > c->most) unlinkat(c->folder, e[i].name, 0);
    free(e);
}
