/* SPDX-License-Identifier: MIT */
/* The table of answers: each claim names a test that exists, no family is claimed before all that it needs, and nothing looks at who asks */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "g57_calls.h"
#include "g57_claims.h"

static const struct { const char *name, *test; char kind; } flags[] = {
#define FACT(name) {#name, NULL, 'F'},
#define YES(name, test) {#name, test, 'Y'},
#define LATER(name, test) {#name, test, 'L'},
#define NO(name) {#name, NULL, 'N'},
#include "g57_flags.def"
};
enum { FLAGS = sizeof(flags) / sizeof(*flags) };

static char *text_of(const char *path) { /* from the root of the checkout */
    char full[1024];
    snprintf(full, sizeof(full), "%.*s/%s", (int)(strstr(__FILE__, "/gpu/plugin/") - __FILE__), __FILE__, path);
    FILE *const f = fopen(full, "r");
    if (!f) return NULL;
    char *const text = calloc(1, 1 << 20);
    (void)!fread(text, 1, (1 << 20) - 1, f);
    return fclose(f), text;
}
static char *metal_tests[6];
static bool exists(const char *test) {
    char s[200];
    if (!strncmp(test, "metal:", 6)) {
        bool there = false;
        snprintf(s, sizeof(s), "{\"%s\", test_", test + 6);
        for (unsigned i = 0; i < 6; i++) there |= strstr(metal_tests[i], s) != NULL;
        return there;
    }
    snprintf(s, sizeof(s), "gpu/native/test/%s.c", test);
    char *const text = text_of(s);
    return free(text), text != NULL;
}

int main(void) {
    static const char *const tests[6] = {"metal_test", "order", "memory", "drawing", "features", "claims"};
    for (unsigned i = 0; i < 6; i++) {
        char name[100];
        snprintf(name, sizeof(name), "gpu/metal-test/%s.m", tests[i]);
        CHECK((metal_tests[i] = text_of(name)) != NULL, "%s", name);
        if (!metal_tests[i]) return check_end("device_claims");
    }
    unsigned yes = 0, later = 0, unwritten = 0;
    for (unsigned i = 0; i < FLAGS; i++) {
        for (unsigned k = 0; k < i; k++) CHECK(strcmp(flags[i].name, flags[k].name), "%s is there twice", flags[i].name);
        if (flags[i].kind == 'Y') yes++, CHECK(exists(flags[i].test), "%s rests on %s, which isn't there", flags[i].name, flags[i].test);
        if (flags[i].kind == 'L') later++, unwritten += !*flags[i].test, CHECK(!*flags[i].test || exists(flags[i].test), "%s waits for %s, which isn't there", flags[i].name, flags[i].test);
    }
    bool can[3] = {true, true, true};
    for (unsigned i = 0; i < g57_need_count; i++) {
        const struct g57_need *const n = &g57_needs[i];
        CHECK(n->families && n->families < 8, "%s", n->what);
        CHECK(*n->test ? exists(n->test) : n->state != G57_YES, "\"%s\" rests on \"%s\"", n->what, n->test);
        for (int f = 0; f < 3; f++) if (n->families & 1 << f && n->state != G57_YES) can[f] = false;
    }
    for (long f = -10; f < 20000; f++) {
        const bool may = f == 3001 ? can[0] : f == 1001 ? can[1] : f == 1002 ? can[1] && can[2] : false;
        CHECK(g57_family(f) == may, "family %ld", f);
    }

    const struct g57_info info = {.largest_memory = 1ull << 30};
    const struct g57_limits l = g57_limits(&info);
    CHECK(l.group_threads == 1024 && G57_GROUP_THREADS == 1024, "%u", l.group_threads);
    CHECK(l.buffer == 1ull << 30 && l.no_copy_align == G57_PAGE);
    CHECK(l.targets && l.argument_buffers && l.argument_textures && l.argument_samplers && l.device_samplers, "Metal ends the program if one of these is 0");
    const uint32_t aligns[] = {l.constant_align, l.linear_align, l.surface_align, l.surface_read_align, l.device_linear_align, l.device_linear_read_align, l.group_memory_align};
    for (unsigned i = 0; i < 7; i++) CHECK(aligns[i] && !(aligns[i] & (aligns[i] - 1)), "%u: %u", i, aligns[i]);
    /* What a flag says no to has no limit above "one" either */
    CHECK(!l.tile_buffers && !l.tile_textures && !l.tile_samplers && !l.tile_bytes && !l.tile_pixels && !l.tessellation && !l.acceleration_levels && l.viewports == 1 && l.amplification == 1);

    float xy[4][2], x = 0, y = 0;
    CHECK(!g57_sample_positions(2, xy) && !g57_sample_positions(8, xy) && g57_sample_positions(1, xy) && xy[0][0] == .5f && xy[0][1] == .5f);
    CHECK(g57_sample_positions(4, xy));
    for (int i = 0; i < 4; i++) x += xy[i][0], y += xy[i][1];
    CHECK(x == 2 && y == 2, "the samples' middle is %f %f", x / 4, y / 4);

    /* The same for every program */
    static const char *const files[] = {"gpu/plugin/g57_claims.c", "gpu/plugin/g57_flags.def", "gpu/plugin/refusals.m", "gpu/plugin/device.m"};
    static const char *const asks[] = {"getenv", "getpid", "getprogname", "__progname", "proc_name", "proc_pid", "NSBundle", "CFBundle", "processInfo", "sysctl", "csops"};
    for (unsigned i = 0; i < 4; i++) {
        char *const text = text_of(files[i]);
        CHECK(text != NULL, "%s", files[i]);
        for (unsigned a = 0; text && a < sizeof(asks) / sizeof(*asks); a++) {
            unsigned n = 0;
            for (const char *at = text; (at = strstr(at, asks[a])); at++) n++;
            CHECK(n == (i == 3 && !strcmp(asks[a], "getprogname")), "%s asks %s %u times", files[i], asks[a], n); /* once, for the folder of compiled shaders */
        }
        free(text);
    }
    for (unsigned i = 0; i < 6; i++) free(metal_tests[i]);
    printf("%u answers by name, %u rest on a test, %u wait for the phone, %u of these for a test, too\n", (unsigned)FLAGS, yes, later, unwritten);
    return check_end("device_claims");
}
