/* Opens the GPU's driver as the Metal plug-in does, without Metal, and prints what each step returns (IOReturn, 0 is good).
 *   gpu_open [HOW MANY]    connections that are open at the same time, 3 unless told; 0xe00002bd: no memory, 0xe00002c7: unsupported type */
#include <stdint.h>
int printf(const char *, ...);
int atoi(const char *);
extern unsigned mach_task_self_;
void *IOServiceMatching(const char *);
unsigned IOServiceGetMatchingService(unsigned, void *);
int IOServiceOpen(unsigned, unsigned, uint32_t, unsigned *);
int IOServiceClose(unsigned);
int IORegistryEntryGetName(unsigned, char *);
int IOConnectCallScalarMethod(unsigned, uint32_t, const uint64_t *, uint32_t, uint64_t *, uint32_t *);
int IOConnectCallStructMethod(unsigned, uint32_t, const void *, __SIZE_TYPE__, void *, __SIZE_TYPE__ *);
uint64_t clock_gettime_nsec_np(int);
enum { TYPE = 0x4D414C03, MALI_INFO = 0x100, BO_ALLOC = 0x101, BO_FREE = 0x103, BO_UNMAPPED = 1u << 2, MONOTONIC = 6, MOST = 64 };

int main(int argc, char **argv) {
    const int n = argc > 1 ? atoi(argv[1]) : 3;
    static unsigned open[MOST];
    const unsigned service = IOServiceGetMatchingService(0, IOServiceMatching("IOAccelerator"));
    static char name[128] = "none";
    if (service) IORegistryEntryGetName(service, name);
    printf("service %x %s\n", service, name);
    int bad = !service;
    for (int i = 0; service && i < n && i < MOST; i++) {
        const uint64_t from = clock_gettime_nsec_np(MONOTONIC);
        const int opened = IOServiceOpen(service, mach_task_self_, TYPE, &open[i]);
        printf("connection %d: open %x in %llu us", i + 1, opened, (clock_gettime_nsec_np(MONOTONIC) - from) / 1000);
        if (opened) { printf("\n"), bad++, open[i] = 0; continue; }
        static uint32_t mali[18];
        uint64_t out[3];
        __SIZE_TYPE__ size = sizeof(mali);
        const int asked = IOConnectCallStructMethod(open[i], MALI_INFO, 0, 0, mali, &size);
        printf(", info %x (version %u)", asked, mali[0]);
        bad += asked != 0;
        static const uint64_t sizes[] = {16384, 1 << 20, 8 << 20};
        for (int s = 0; s < 3; s++) {
            const uint64_t in[2] = {sizes[s], BO_UNMAPPED};
            uint32_t three = 3;
            const int r = IOConnectCallScalarMethod(open[i], BO_ALLOC, in, 2, out, &three);
            printf(", %llu KB %x", sizes[s] >> 10, r);
            if (r) bad++; else IOConnectCallScalarMethod(open[i], BO_FREE, out, 1, 0, 0);
        }
        printf("\n");
    }
    for (int i = 0; i < MOST; i++) if (open[i]) IOServiceClose(open[i]);
    return bad != 0;
}
