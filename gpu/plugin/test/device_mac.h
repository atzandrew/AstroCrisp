/* SPDX-License-Identifier: MIT */
/* For gpu/native/test/fake_g57.cpp on macOS, included before it: the three things of Linux that it uses and that are missing there */
#pragma once
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

enum { MFD_CLOEXEC = 1 };
static inline int memfd_create(const char *what, unsigned) {
    static _Atomic(unsigned) number;
    char name[64];
    snprintf(name, sizeof(name), "/%s.%d.%u", what, getpid(), number++);
    const int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    return shm_unlink(name), fd;
}
/* A condition there only knows the time of day, or how long from now */
static inline int pthread_condattr_setclock(pthread_condattr_t *, clockid_t) { return 0; }
static inline int timedwait_monotonic(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *until) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const long long left = ((long long)until->tv_sec - now.tv_sec) * 1000000000 + until->tv_nsec - now.tv_nsec, most = 86400ll * 1000000000;
    const long long ns = left < 0 ? 0 : left > most ? most : left;
    const struct timespec t = {(time_t)(ns / 1000000000), (long)(ns % 1000000000)};
    const int r = pthread_cond_timedwait_relative_np(c, m, &t);
    return left > most ? 0 : r;
}
#define pthread_cond_timedwait timedwait_monotonic
