/* SPDX-License-Identifier: MIT */
/* vertex-stores.patch: a vertex function that stores (../test/shaders/keeps_corner.ll), through the whole compiler. The GPU runs the code's first part for the position and the
 * second for the varyings. Its store and its atomic have to be in the first only, which is looked up in the code itself */
#include "pipelines_air.h" /* ../../plugin/test */
#include "compiler/glsl_types.h"
#include "mali_compile.h"

void disassemble_valhall(FILE *fp, const void *code, size_t size, bool verbose);
static unsigned count(const char *text, const char *what) {
    unsigned n = 0;
    while ((text = strstr(text, what))) n++, text++;
    return n;
}
static char *read_code(const struct util_dynarray *code, size_t from, size_t to) {
    char *text = NULL;
    size_t n;
    FILE *const f = open_memstream(&text, &n);
    disassemble_valhall(f, (const char *)code->data + from, to - from, false), fclose(f);
    return text;
}
int main(void) {
    static struct mali_function v, f;
    char err[500] = "";
    glsl_type_singleton_init_or_ref();
    const struct air corner = air_of_file("keeps_corner"), picture = air_of_file("picture");
    struct mali_fixed fixed = {.samples = 1, .format = {PIPE_FORMAT_R8G8B8A8_UNORM}};
    fixed.blend[0].color_mask = 15;
    if (!mali_compile_pair(&(struct mali_source){.air = corner.data, .size = corner.size, .name = "keeps_corner"}, &(struct mali_source){.air = picture.data, .size = picture.size, .name = "picture"},
                           &fixed, 0, &v, &f, err, sizeof(err)) || !v.info.vs.secondary_enable) return printf("stores: WRONG, %s\n", *err ? err : "no second part"), 1;
    const char *const first = read_code(&v.code, 0, v.info.vs.secondary_offset), *const second = read_code(&v.code, v.info.vs.secondary_offset, v.code.size);
    const unsigned n[] = {count(first, "STORE.i32"), count(first, "ATOM"), count(second, "STORE.i32"), count(second, "ATOM"), count(second, "STORE") + count(second, "ST_CVT")};
    const bool right = n[0] == 1 && n[1] == 1 && !n[2] && !n[3] && n[4]; /* the last: the varying itself, or this looks at nothing */
    printf("stores: %s, stores and atomics for the position %u and %u, for the varyings %u and %u\n", right ? "right" : "WRONG", n[0], n[1], n[2], n[3]);
    return !right;
}
