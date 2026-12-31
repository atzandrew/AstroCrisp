/* As eventfd.h */
#pragma once
#include <errno.h>
#include <time.h>
#define TFD_CLOEXEC 0
struct itimerspec { struct timespec it_interval, it_value; };
static inline int timerfd_create(int c, int f) { (void)c, (void)f; errno = ENOSYS; return -1; }
static inline int timerfd_settime(int fd, int f, const struct itimerspec *n, struct itimerspec *o) { (void)fd, (void)f, (void)n, (void)o; errno = ENOSYS; return -1; }
