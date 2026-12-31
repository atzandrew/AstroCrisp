/* Only Mesa's performance counters use these, and they find that there are none */
#pragma once
#include <errno.h>
#include <stdint.h>
typedef uint64_t eventfd_t;
static inline int eventfd(unsigned v, int f) { (void)v, (void)f; errno = ENOSYS; return -1; }
static inline int eventfd_read(int fd, eventfd_t *v) { (void)fd, (void)v; errno = ENOSYS; return -1; }
static inline int eventfd_write(int fd, eventfd_t v) { (void)fd, (void)v; errno = ENOSYS; return -1; }
#include <sched.h>
static inline int sched_setscheduler(int pid, int policy, const struct sched_param *p) { (void)pid, (void)policy, (void)p; errno = ENOSYS; return -1; }
