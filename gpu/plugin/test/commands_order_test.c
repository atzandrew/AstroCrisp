/* SPDX-License-Identifier: MIT */
/* Random programs over the strangest kernel: commands_order_test [COMMAND BUFFERS [FIRST SEED]] */
#include "commands_kernel.h"

#if __has_feature(thread_sanitizer)
#define MOST 300000 /* nine times slower there */
#else
#define MOST 1000000
#endif
int main(int count, char **argument) {
    const uint64_t wanted = count > 1 ? strtoull(argument[1], NULL, 0) : MOST;
    uint64_t done = 0, all_units = 0;
    if (!open_all()) return 2;
    for (seed_now = count > 2 ? (uint32_t)strtoul(argument[2], NULL, 0) : 1; done < wanted; seed_now++) {
        chance_state = seed_now * 0x9e3779b97f4a7c15ull | 1;
        pthread_mutex_lock(&world);
        newest = any(2), full_every = any(4) ? 0 : 50 + any(100), memory_every = any(8) ? 0 : 200 + any(200), refuse_every = any(8) ? 0 : 20 + any(200);
        const uint32_t n = any(20) ? 1 + any(any(10) ? 60 : 200) : BUFFERS;
        random_program(n, any(30) ? 1 + any(5) : QUEUES);
        pthread_mutex_unlock(&world);
        new_events();
        if (!run_program()) return check_end("commands over the strangest kernel"); /* threads may still use it all */
        drop_events();
        done += n, all_units += unit_count;
        atomic_fetch_add(&checks_done, 1);
    }
    close_all();
    printf("%llu command buffers, %llu units, %llu submissions, %llu times full, up to %llu items and %llu waits\n", (unsigned long long)done, (unsigned long long)all_units,
           (unsigned long long)submissions, (unsigned long long)fulls, (unsigned long long)longest, (unsigned long long)most_points);
    return check_end("commands over the strangest kernel");
}
