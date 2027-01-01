/* SPDX-License-Identifier: MIT */
/* For every test: CHECK(what has to be true, "what there is instead %d", n), or only CHECK(what has to be true), says what is wrong and goes on. At the end: return check_end("what was tested");
 * It is an expression. A comma inside of [ ] needs a pair of ( ) around it. */
#pragma once
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
static atomic_uint checks_done, checks_failed;
__attribute__((format(printf, 4, 5), unused)) static void check_failed(const char *file, int line, const char *what, const char *format, ...) {
    if (atomic_fetch_add(&checks_failed, 1) >= 20) return;
    char s[400];
    va_list a;
    va_start(a, format), vsnprintf(s, sizeof(s), format, a), va_end(a);
    fprintf(stderr, "FAIL %s:%d: %s%s%s\n", file, line, what, *s ? ": " : "", s);
}
#pragma clang diagnostic ignored "-Wformat-zero-length"
#define CHECK(is, ...) ((void)atomic_fetch_add(&checks_done, 1), (is) ? (void)0 : check_failed(__FILE_NAME__, __LINE__, #is, "" __VA_ARGS__))
__attribute__((unused)) static int check_end(const char *what) {
    fflush(NULL);
    printf("%s: %u right, %u wrong\n", what, atomic_load(&checks_done) - atomic_load(&checks_failed), atomic_load(&checks_failed));
    return atomic_load(&checks_failed) != 0;
}
