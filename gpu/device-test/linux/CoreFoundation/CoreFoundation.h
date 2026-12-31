/* What Malum's mali_gallium_ctx.c takes from macOS to find a folder for its shader cache. On Linux it gets none. */
#pragma once
#include <stddef.h>
#include <unistd.h>
typedef const void *CFBundleRef, *CFStringRef;
#define kCFStringEncodingUTF8 0
#define _CS_DARWIN_USER_CACHE_DIR (-1)
#define _CS_DARWIN_USER_TEMP_DIR (-1)
static inline CFBundleRef CFBundleGetMainBundle(void) { return NULL; }
static inline CFStringRef CFBundleGetIdentifier(CFBundleRef b) { (void)b; return NULL; }
static inline int CFStringGetCString(CFStringRef s, char *to, size_t n, int e) { (void)s; (void)to; (void)n; (void)e; return 0; }
static inline const char *getprogname(void) { return "device-test"; }
static inline int issetugid(void) { return 0; }
