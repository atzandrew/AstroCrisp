// SPDX-License-Identifier: MIT
/* disk DEVICE BLOCKS: reads a disk of 4 KiB blocks with eight threads at a time, any size up to 3 MiB, to any address. Each 8 bytes of the disk
 * have to be their own place, divided by 8 (a test disk for boot/run_qemu.py --storage, not one of the Astro's). */
typedef unsigned long u64;
int printf(const char *, ...);
int atoi(const char *);
int open(const char *, int, ...);
long pread(int, void *, u64, long);
void *valloc(u64);
int pthread_create(void **, const void *, void *(*)(void *), void *);
int pthread_join(void *, void **);

enum { THREADS = 8, READS = 150, MOST = 3 << 20 };
static int file;
static u64 blocks;
struct job {
    u64 seed, bytes, bad;
};

static void *run(void *of) {
    struct job *job = of;
    unsigned char *memory = valloc(MOST + 16384);
    for (int i = 0; i < READS; ++i) {
        u64 r = job->seed = job->seed * 6364136223846793005ul + 1442695040888963407ul;
        r >>= 20;
        const u64 bytes = (r % 3 ? r / 3 % 16 + 1 : r / 3 % 768 + 1) * 4096, first = (r >> 12) % (blocks - 768), off = i % 4 ? (r >> 5) % 512 * 8 : 0;
        u64 *to = (u64 *)(memory + off);
        if (pread(file, to, bytes, (long)(first * 4096)) != (long)bytes) {
            ++job->bad;
            continue;
        }
        for (u64 k = 0; k < bytes / 8; ++k)
            if (to[k] != first * 512 + k) {
                ++job->bad;
                break;
            }
        job->bytes += bytes;
    }
    return 0;
}

int main(int count, char **words) {
    static struct job jobs[THREADS];
    void *threads[THREADS];
    u64 bytes = 0, bad = 0;
    if (count < 3 || (file = open(words[1], 0)) < 0) return 1;
    blocks = (u64)atoi(words[2]);
    for (int i = 0; i < THREADS; ++i) {
        jobs[i].seed = (u64)i + 1;
        if (pthread_create(&threads[i], 0, run, &jobs[i])) return 1;
    }
    for (int i = 0; i < THREADS; ++i) {
        pthread_join(threads[i], 0);
        bytes += jobs[i].bytes;
        bad += jobs[i].bad;
    }
    printf("%d reads, %lu MiB, %lu bad\n", THREADS * READS, bytes >> 20, bad);
    return bad != 0;
}
