/* What Malum's mali_gallium_ctx.c asks to find a folder for its shader cache. The test does without one. */
#pragma once
#include <stddef.h>
#include <unistd.h>
typedef const void *CFBundleRef, *CFStringRef;
#define kCFStringEncodingUTF8 0
static inline CFBundleRef CFBundleGetMainBundle(void) { return NULL; }
static inline CFStringRef CFBundleGetIdentifier(CFBundleRef b) { (void)b; return NULL; }
static inline int CFStringGetCString(CFStringRef s, char *to, size_t n, int e) { (void)s, (void)to, (void)n, (void)e; return 0; }
