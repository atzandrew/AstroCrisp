/* SPDX-License-Identifier: MIT */
#include "mali_guard.h"

#include <llvm-c/ErrorHandling.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct guard { jmp_buf back; char *why; size_t size; };
static __thread struct guard *guard; /* of this thread, while it is in mali_guarded */

static _Noreturn void failed(const char *what, const char *file, int line) {
    struct guard *const g = guard;
    const char *const name = file && strrchr(file, '/') ? strrchr(file, '/') + 1 : file;
    if (!g) fprintf(stderr, "%s:%d: %s\n", name ? name : "?", line, what), abort(); /* not in a compilation: as ever */
    if (name) snprintf(g->why, g->size, "the compiler failed its own check in %s:%d: %s", name, line, what);
    else snprintf(g->why, g->size, "the compiler gave up: %s", what);
    guard = NULL;
    longjmp(g->back, 1);
}
/* What assert() calls. Mesa is linked into us, so it takes these and not the system's. Nobody outside sees them */
#ifdef __APPLE__
__attribute__((visibility("hidden"))) _Noreturn void __assert_rtn(const char *function, const char *file, int line, const char *what) { failed(what, file, line); }
#else
_Noreturn void __assert_fail(const char *what, const char *file, unsigned line, const char *function) { failed(what, file, (int)line); }
#endif
/* What Mesa's validation calls when it has printed what is wrong, and LLVM in some places */
#ifdef __APPLE__
__attribute__((visibility("hidden")))
#endif
_Noreturn void abort(void) {
    if (guard) failed("it was not valid (see stderr)", NULL, 0);
    signal(SIGABRT, SIG_DFL), raise(SIGABRT);
    _exit(134);
}

static void fatal(const char *why) { failed(why, NULL, 0); }
static void install(void) { LLVMInstallFatalErrorHandler(fatal); }

bool mali_guarded(void (*f)(void *), void *context, char *why, size_t size) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    struct guard g = {.why = why, .size = size};
    pthread_once(&once, install);
    guard = &g;
    if (setjmp(g.back)) return false;
    f(context);
    guard = NULL;
    return true;
}
