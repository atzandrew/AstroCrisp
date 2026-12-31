/* Runs the cases of gen.py on the Astro's GPU, through the code that the Metal plug-in uses.
 *
 * run_cases RESULTS CASE...: writes RESULTS/NAME.got for each, laid out as the reference's NAME.want. Every case has a process of its own,
 * so one that crashes or hangs costs only itself. */
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "case.h"
#include "mfcs.h"
#include "panfrost_bo.h"

static uint32_t place(const struct blob *b, void **at) {
    const uint32_t handle = bo_new(b->size < 4096 ? 4096 : b->size, at);
    if (!handle) { puts("no memory"); exit(1); }
    memcpy(*at, b->data, b->size);
    return handle;
}
/* rows of 8-byte pixels, 64 bytes aligned as the plug-in has them */
static uint32_t place_picture(uint32_t texel, uint32_t w, uint32_t h, const uint8_t *from, void **at, uint32_t *pitch) {
    *pitch = (texel * w + 63) & ~63u;
    const uint32_t size = *pitch * h, handle = bo_new(size < 4096 ? 4096 : size, at);
    if (!handle) { puts("no memory"); exit(1); }
    for (uint32_t y = 0; y < h; y++) memcpy((uint8_t *)*at + y * *pitch, from + texel * w * y, texel * w);
    return handle;
}
static void out_picture(FILE *f, uint32_t texel, const void *at, uint32_t w, uint32_t h, uint32_t pitch) {
    uint8_t *tight = malloc(texel * w * h);
    for (uint32_t y = 0; y < h; y++) memcpy(tight + texel * w * y, (const uint8_t *)at + y * pitch, texel * w);
    case_out(f, tight, texel * w * h), free(tight);
}

/* What a function reaches through argument buffers is bound at numbers that the translator chose. */
typedef int indirect_fn(const void *pipeline, unsigned what, unsigned i, unsigned *slot, unsigned *buffer, unsigned *id);
static int of_kernel(const void *p, unsigned what, unsigned i, unsigned *slot, unsigned *buffer, unsigned *id) {
    return mfcs_pipeline_indirect(p, what, i, slot, buffer, id);
}
static int of_fragment(const void *p, unsigned what, unsigned i, unsigned *slot, unsigned *buffer, unsigned *id) {
    return (what == 0 ? mfrp_pipeline_indirect : what == 1 ? mfrp_pipeline_indirect_texture : mfrp_pipeline_indirect_sampler)(p, 1, i, slot, buffer, id);
}
static int bind_entries(const struct test_case *t, const void *pipeline, indirect_fn *of, struct mfcs_buffer *buffers, const struct mfcs_buffer *all_buffers,
                        struct mfcs_texture *textures, const struct mfcs_texture *all_textures, struct mfcs_sampler *samplers, const struct mfcs_sampler *all_samplers) {
    unsigned slot, buffer, id;
    for (unsigned what = 0; what < 3; what++)
        for (unsigned i = 0; of(pipeline, what, i, &slot, &buffer, &id); i++) {
            uint32_t e = 0;
            while (e < t->entries && (t->entry[e].what != what || t->entry[e].id != id || t->buffer[t->entry[e].buffer].slot != buffer)) e++;
            if (e == t->entries) { printf("no entry %u in argument buffer %u\n", id, buffer); return 0; }
            const uint32_t item = t->entry[e].item;
            if (what == 0) buffers[slot] = all_buffers[item];
            else if (what == 1) textures[slot] = all_textures[item];
            else samplers[slot] = all_samplers[item];
        }
    return 1;
}

static int run(const struct test_case *t, const char *folder) {
    static struct mfcs_constants constants;
    static struct mfcs_bindings b;
    static struct mfrp_draw_state s = {.depth_compare = 7};
    char err[1024] = "", name[256], function[256], path[600];
    snprintf(name, sizeof(name), "%.*s", (int)t->name.size, t->name.data);
    snprintf(function, sizeof(function), "%.*s", (int)t->function.size, t->function.data);
    if (!mfcs_init(0)) { puts("no GPU"); return 1; }
    for (uint32_t i = 0; i < t->constants; i++) {
        const uint32_t n = t->constant[i].index;
        if (n >= 128) { puts("function constant out of range"); return 1; }
        constants.set[n / 64] |= 1ull << n % 64, memcpy(constants.bytes[n], t->constant[i].value, 16);
    }
    struct mfcs_buffer *buffers = t->stage ? s.fs.buffers : b.buffers;
    struct mfcs_texture *textures = t->stage ? s.fs.textures : b.textures;
    struct mfcs_sampler *samplers = t->stage ? s.fs.samplers : b.samplers;
    void *buffer[MAX_ITEMS], *texture[MAX_ITEMS], *target[8];
    uint32_t pitch[MAX_ITEMS], target_pitch[8];
    static struct mfcs_buffer all_buffers[MAX_ITEMS];
    static struct mfcs_texture all_textures[MAX_ITEMS];
    static struct mfcs_sampler all_samplers[MAX_ITEMS];
    for (uint32_t i = 0; i < t->buffers; i++) {
        all_buffers[i] = (struct mfcs_buffer){.handle = place(&t->buffer[i].data, &buffer[i]), .size = t->buffer[i].data.size};
        if (t->buffer[i].slot != NO_SLOT) buffers[t->buffer[i].slot] = all_buffers[i];
    }
    for (uint32_t i = 0; i < t->textures; i++) {
        const uint32_t w = t->texture[i].width, h = t->texture[i].height, layers = t->texture[i].layers;
        if (t->texture[i].slot >= MFCS_MAX_TEXTURES && t->texture[i].slot != NO_SLOT) { puts("texture slot out of range"); return 1; }
        const uint32_t handle = place_picture(8, w, h * layers, t->texture[i].data.data, &texture[i], &pitch[i]);
        all_textures[i] = (struct mfcs_texture){.handle = handle, .width = w, .height = h, .pitch = pitch[i],
            .pixel_format = t->texture[i].format, .kind = (uint8_t)t->texture[i].kind, .layers = layers, .levels = 1};
        if (t->texture[i].slot != NO_SLOT) textures[t->texture[i].slot] = all_textures[i];
    }
    for (uint32_t i = 0; i < t->samplers; i++) {
        const uint8_t linear = (uint8_t)t->sampler[i].linear, address = (uint8_t)t->sampler[i].address;
        all_samplers[i] = (struct mfcs_sampler){.valid = 1, .min_linear = linear, .mag_linear = linear,
            .addr_s = address, .addr_t = address, .addr_r = address, .normalized = (uint8_t)t->sampler[i].normalized};
        if (t->sampler[i].slot != NO_SLOT) samplers[t->sampler[i].slot] = all_samplers[i];
    }
    uint64_t us = 0;
    struct timespec a, z;
    clock_gettime(CLOCK_MONOTONIC, &a);
    if (!t->stage) {
        b.imageblock_width = t->imageblock[0], b.imageblock_height = t->imageblock[1];
        for (uint32_t i = 0; i < t->threadgroups; i++) b.threadgroup_length[t->threadgroup[i].slot] = t->threadgroup[i].size;
        struct mfcs_pipeline *p = mfcs_pipeline_create_raw(t->air.data, t->air.size, function, constants.set,
                                                           (const uint8_t(*)[16])constants.bytes, err, sizeof(err));
        if (p && !bind_entries(t, p, of_kernel, buffers, all_buffers, textures, all_textures, samplers, all_samplers)) return 1;
        if (!p || !mfcs_dispatch(p, &b, t->groups, t->threads, t->grid[0] ? t->grid : NULL, err, sizeof(err))) { puts(err); return 1; }
    } else {
        struct mfrp_pipeline_desc d = {.vs_name = "test_vertex", .vs_bitcode = t->vertex_air.data, .vs_size = t->vertex_air.size,
            .fs_name = function, .fs_bitcode = t->air.data, .fs_size = t->air.size, .fs_constants = &constants, .sample_count = 1,
            .rasterization_enabled = 1};
        struct mfrp_pass_desc pd = {.width = t->width, .height = t->height, .samples = 1, .layers = 1};
        for (uint32_t i = 0; i < t->targets; i++) {
            const uint32_t n = t->target[i].index;
            const uint32_t handle = place_picture(t->target[i].format == 123 ? 16 : 8, t->width, t->height, t->target[i].data.data, &target[i], &target_pitch[i]);
            d.color[n] = (struct mfrp_color_desc){.pixel_format = t->target[i].format};
            pd.color[n] = (struct mfrp_attachment){.pixel_format = t->target[i].format, .handle = handle, .width = t->width,
                                                   .height = t->height, .pitch = target_pitch[i], .load = 1, .store = 1};
        }
        for (uint32_t i = 0; i < t->results; i++) /* red is 8 */
            d.color[t->result[i].target].write_mask = (uint8_t)(15 & ~(15 >> t->result[i].components));
        s.pipeline = mfrp_pipeline_create(&d, err, sizeof(err));
        struct mfrp_pass *pass = s.pipeline ? mfrp_pass_begin(&pd, err, sizeof(err)) : NULL;
        if (!pass) { puts(err); return 1; }
        if (!bind_entries(t, s.pipeline, of_fragment, buffers, all_buffers, textures, all_textures, samplers, all_samplers)) return 1;
        s.indirect_bound = 1;
        s.viewport[2] = t->width, s.viewport[3] = t->height, s.viewport[5] = 1;
        s.vs.buffers[0].bytes = t->vertices.data, s.vs.buffers[0].bytes_len = t->vertices.size;
        const struct mfrp_draw draw = {.primitive = 3, .vertex_count = 3, .instance_count = 1};
        if (!mfrp_draw(pass, &s, &draw, err, sizeof(err))) { mfrp_pass_abort(pass), puts(err); return 1; }
        if (!mfrp_pass_end(pass, &us, err, sizeof(err))) { puts(err); return 1; }
    }
    clock_gettime(CLOCK_MONOTONIC, &z);
    snprintf(path, sizeof(path), "%s/%s.got", folder, name);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return 1; }
    for (uint32_t i = 0; i < t->buffers; i++)
        if (t->buffer[i].out) case_out(f, buffer[i], t->buffer[i].data.size);
    for (uint32_t i = 0; i < t->textures; i++)
        if (t->texture[i].out) out_picture(f, 8, texture[i], t->texture[i].width, t->texture[i].height * t->texture[i].layers, pitch[i]);
    for (uint32_t i = 0; i < t->targets; i++) out_picture(f, t->target[i].format == 123 ? 16 : 8, target[i], t->width, t->height, target_pitch[i]);
    fclose(f);
    printf("ran, %.0f ms with compiling\n", (z.tv_sec - a.tv_sec) * 1e3 + (z.tv_nsec - a.tv_nsec) / 1e6);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
    mkdir(argv[1], 0755);
    int bad = 0;
    for (int i = 2; i < argc; i++) {
        static struct test_case t;
        size_t size;
        uint8_t *data = case_file(argv[i], &size);
        case_read(data, &t);
        printf("%.*s: ", (int)t.name.size, t.name.data), fflush(stdout);
        const pid_t pid = fork();
        if (!pid) { alarm(40); const int r = run(&t, argv[1]); fflush(stdout); _exit(r); }
        int status;
        waitpid(pid, &status, 0);
        if (WIFSIGNALED(status)) printf("died of signal %d\n", WTERMSIG(status));
        bad += status != 0, free(data);
        fflush(stdout);
    }
    printf("%d cases, %d did not run\n", argc - 2, bad);
    return 0;
}
