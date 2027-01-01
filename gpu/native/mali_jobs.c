/* SPDX-License-Identifier: MIT */
/* The formats are Mesa's (src/panfrost/genxml/v9.xml) and so is the code that packs textures (src/panfrost/lib). */
#include "mali_jobs_private.h"

#include <math.h>
#include <string.h>

#include "drm-uapi/drm_fourcc.h"
#include "pan_encoder.h"
#include "pan_format.h"
#include "pan_mod.h"
#include "pan_shader.h"
#include "pan_texture.h"
#include "util/half_float.h"

enum { MOST_LOCAL = 16 << 20 };

struct mali_ptr mali_take(struct mali_pool *p, uint32_t size, uint32_t align) {
    uint32_t skip = -(uint32_t)p->at.gpu & (align - 1);
    if (!p->at.gpu || (uint64_t)skip + size > p->left) {
        p->at = p->more(p->context, size, &p->left), skip = 0;
        if (!p->at.gpu) return p->left = 0, p->at;
    }
    const struct mali_ptr r = {p->at.gpu + skip, p->at.cpu ? (uint8_t *)p->at.cpu + skip : NULL};
    p->at.gpu = r.gpu + size, p->at.cpu = r.cpu ? (uint8_t *)r.cpu + size : NULL, p->left -= skip + size;
    return r;
}

/* ---- programs ---- */

static uint64_t describe(struct mali_pool *descriptors, const struct pan_shader_info *info, uint64_t binary, unsigned registers, uint64_t preload, enum mali_warp_limit warp) {
    const struct mali_ptr at = MALI_TAKE(descriptors, SHADER_PROGRAM);
    if (!at.gpu) return 0;
    struct mali_shader_program_packed packed;
    pan_pack(&packed, SHADER_PROGRAM, c) {
        c.stage = pan_shader_stage(info);
        if (info->stage == MESA_SHADER_VERTEX) c.vertex_warp_limit = warp;
        if (info->stage == MESA_SHADER_FRAGMENT) c.fragment_coverage_bitmask_type = MALI_COVERAGE_BITMASK_TYPE_GL, c.requires_helper_threads = info->contains_barrier;
        c.register_allocation = pan_register_allocation(registers);
        c.binary = binary;
        c.preload.r48_r63 = preload >> 48;
        c.flush_to_zero_mode = !info->ftz_fp32 ? MALI_FLUSH_TO_ZERO_MODE_PRESERVE_SUBNORMALS : info->ftz_fp16 ? MALI_FLUSH_TO_ZERO_MODE_ALWAYS : MALI_FLUSH_TO_ZERO_MODE_DX11;
    }
    memcpy(at.cpu, &packed, sizeof(packed));
    return at.gpu;
}
bool mali_program_make(struct mali_program *p, const struct mali_function *f, struct mali_pool *code, struct mali_pool *descriptors) {
    const struct pan_shader_info *const i = &f->info;
    *p = (struct mali_program){.function = f};
    if (!f->code.size) return true;
    const struct mali_ptr binary = mali_take(code, f->code.size, 128);
    if (!binary.gpu) return false;
    memcpy(binary.cpu, f->code.data, f->code.size);
    p->descriptor = describe(descriptors, i, binary.gpu, i->work_reg_count, i->preload, MALI_WARP_LIMIT_HALF);
    if (i->stage != MESA_SHADER_VERTEX) return p->descriptor;
    p->plain = describe(descriptors, i, binary.gpu + i->vs.no_psiz_offset, i->work_reg_count, i->preload, MALI_WARP_LIMIT_HALF);
    if (i->vs.secondary_enable && !(p->varying = describe(descriptors, i, binary.gpu + i->vs.secondary_offset, i->vs.secondary_work_reg_count, i->vs.secondary_preload, MALI_WARP_LIMIT_FULL)))
        return false;
    return p->descriptor && p->plain;
}

/* The registers that the hardware loads: what is bound, then the constants that the compiler put there */
static uint64_t registers(struct mali_pool *descriptors, struct mali_pool *to, const struct mali_function *f, uint32_t *table, unsigned *count) {
    const struct mali_bindings *b = &f->bindings;
    const unsigned words = f->info.fau.count;
    uint32_t value[PAN_MAX_PUSH] = {0}, more[ARRAY_SIZE(b->in_memory)];
    struct mali_ptr memory = {0};
    if (b->more && !(memory = mali_take(descriptors, 4 * b->more, 64)).gpu) return 0;
    memcpy(&table[MALI_WORD_MORE], &memory.gpu, 8);
    mali_bindings_fill(b, table, value, more);
    if (b->more) memcpy(memory.cpu, more, 4 * b->more);
    pan_fau_foreach_imm(&f->info.fau, i) value[i] = f->info.fau.words[i].constant;
    *count = DIV_ROUND_UP(words, 2);
    if (!words) return 64; /* nobody reads it, but 0 means that there was no memory */
    const struct mali_ptr at = mali_take(to, 8 * *count, 16);
    if (at.gpu) memcpy(at.cpu, value, 8 * *count);
    return at.gpu;
}

/* ---- jobs ---- */

uint64_t mali_stacks_size(const struct mali_gpu *gpu, uint32_t bytes) { return pan_get_total_stack_size(bytes, gpu->stacks, gpu->core_range); }

uint64_t mali_local_size(const struct mali_gpu *gpu, uint32_t bytes, uint32_t threads, const uint32_t *groups, unsigned parts, struct mali_local *l) {
    const uint32_t size = pan_wls_adjust_size(bytes), most = util_next_power_of_two(DIV_ROUND_UP(gpu->threads / gpu->tasks, threads) * gpu->tasks);
    uint32_t n = groups ? 1 : most;
    for (unsigned i = 0; i < 3 && groups; i++) n = MIN2(n * util_next_power_of_two(MIN2(groups[i], most)), most);
    while (n > 1 && (uint64_t)size * n * gpu->core_range * parts > MOST_LOCAL) n /= 2;
    *l = (struct mali_local){.bytes = size, .instances = n};
    return align64((uint64_t)size * n * gpu->core_range, 4096);
}

static uint64_t storage(struct mali_chain *c, const struct mali_function *f, const struct mali_local *local) {
    struct pan_tls_info info = {0};
    const bool stack = f->info.tls_size;
    if (f->info.tls_size > c->stacks.bytes) return 0;
    if (!local && c->storage[stack]) return c->storage[stack];
    if (stack) info.tls.ptr = c->stacks.gpu, info.tls.size = c->stacks.bytes;
    if (local) info.wls.ptr = local->gpu, info.wls.size = local->bytes, info.wls.instances = local->instances;
    const struct mali_ptr at = MALI_TAKE(c->descriptors, LOCAL_STORAGE);
    if (!at.gpu) return 0;
    struct mali_local_storage_packed packed;
    GENX(pan_emit_tls)(&info, &packed);
    memcpy(at.cpu, &packed, sizeof(packed));
    if (!local) c->storage[stack] = at.gpu;
    return at.gpu;
}

uint64_t mali_storage(struct mali_chain *c, const struct mali_function *f) { return storage(c, f, NULL); }

bool mali_environment(struct mali_chain *c, struct MALI_SHADER_ENVIRONMENT *e, const struct mali_function *f, uint64_t descriptor, const struct mali_tables *tables,
                      uint32_t *words, const struct mali_local *local, bool writes) {
    unsigned count;
    memcpy(&words[MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_TEXELS], &tables->texels, 8);
    const uint64_t fau = registers(c->descriptors, writes ? c->pool : c->descriptors, f, words, &count), own = storage(c, f, local);
    if (!fau || !own) return false;
    e->resources = tables->gpu, e->shader = descriptor, e->thread_storage = own, e->fau = count ? fau : 0, e->fau_count = count;
    return true;
}

void mali_add(struct mali_chain *c, struct mali_ptr job, enum mali_job_type type, unsigned number, const unsigned after[2], bool fills_next) {
    struct mali_job_header_packed packed;
    assert(number <= UINT16_MAX && after[0] <= UINT16_MAX && after[1] <= UINT16_MAX);
    pan_pack(&packed, JOB_HEADER, h) h.type = type, h.index = number, h.suppress_prefetch = fills_next, h.dependency_1 = after[0], h.dependency_2 = after[1];
    memcpy(job.cpu, &packed, sizeof(packed));
    if (c->last) c->last[6] = (uint32_t)job.gpu, c->last[7] = job.gpu >> 32; /* the word 'Next' */
    else c->first = job.gpu;
    c->last = job.cpu, c->jobs++;
}

uint32_t mali_task_fit(const struct mali_gpu *gpu, const struct mali_function *f, uint32_t threads) {
    return MAX2(MIN3(gpu->group_threads, gpu->threads, gpu->registers / (f->info.work_reg_count <= 32 ? 32 : 64)) / threads, 1);
}
/* The job manager cuts a dispatch into tasks of 'step' groups along an axis, and one task runs on one core. So the cut goes along an axis
 * that has something to cut. A task fills a core, but no core gets more than its share (../shader-check/mesa-tasks.patch). mali_helper_dispatch does the same */
static uint32_t split(const struct mali_gpu *gpu, uint32_t fit, const uint32_t groups[3], enum mali_task_axis *axis) {
    const uint64_t enough = (uint64_t)fit * gpu->cores;
    uint64_t total = 1;
    for (unsigned i = 0; i < 3; i++) total = MIN2(total * MIN2(groups[i], enough), enough);
    uint64_t n = DIV_ROUND_UP(total, gpu->cores);
    unsigned a = 0;
    while (a < 2 && n > groups[a]) n = MAX2(n / groups[a], 1), a++;
    *axis = a;
    return MIN3(n, groups[a], (1 << 14) - 1); /* never 0, which would hang the GPU */
}

unsigned mali_dispatch_job(struct mali_chain *c, const struct mali_dispatch *d, bool indirect, struct mali_compute_job *to) {
    const struct mali_function *f = d->program->function;
    if (!d->program->descriptor || (!indirect && (!d->groups[0] || !d->groups[1] || !d->groups[2]))) return MALI_NOTHING;
    uint32_t group[3];
    for (unsigned i = 0; i < 3; i++) group[i] = f->group[0] ? f->group[i] : d->group[i];
    const uint32_t threads = group[0] * group[1] * group[2];
    struct MALI_SHADER_ENVIRONMENT e = {0};
    struct mali_local own;
    const struct mali_local *local = d->local;
    if (!local && f->info.wls_size) {
        const uint64_t size = mali_local_size(c->gpu, f->info.wls_size, threads, indirect ? NULL : d->groups, 1, &own);
        if (!(own.gpu = mali_take(c->local, size, 4096).gpu)) return MALI_NO_MEMORY;
        local = &own;
    }
    const struct mali_ptr job = MALI_TAKE(c->pool, COMPUTE_JOB);
    if (!job.gpu || !mali_environment(c, &e, f, d->program->descriptor, d->tables, d->words, local, indirect)) return MALI_NO_MEMORY;
    struct mali_compute_job_packed packed;
    memset(&packed, 0, sizeof(packed));
    pan_section_pack(&packed, COMPUTE_JOB, PAYLOAD, p) {
        p.workgroup_size_x = group[0], p.workgroup_size_y = group[1], p.workgroup_size_z = group[2];
        p.allow_merging_workgroups = f->info.cs.allow_merging_workgroups;
        if (!indirect) {
            p.workgroup_count_x = d->groups[0], p.workgroup_count_y = d->groups[1], p.workgroup_count_z = d->groups[2];
            p.task_increment = split(c->gpu, mali_task_fit(c->gpu, f, threads), d->groups, &p.task_axis);
        }
        p.compute = e;
    }
    memcpy(job.cpu, &packed, sizeof(packed));
    mali_add(c, job, indirect ? MALI_JOB_TYPE_NOT_STARTED : MALI_JOB_TYPE_COMPUTE, d->number, d->after, d->fills_next);
    if (to) *to = (struct mali_compute_job){job, e.fau};
    return MALI_ADDED;
}
unsigned mali_dispatch(struct mali_chain *c, const struct mali_dispatch *d) { return mali_dispatch_job(c, d, false, NULL); }

void mali_words_grid(uint32_t *words, const uint32_t groups[3], const uint32_t group[3], const uint32_t *grid) {
    uint32_t *const system = words + MALI_WORD_SYSTEM;
    for (int i = 0; i < 3; i++) {
        system[4 * MALI_SYSTEM_GROUPS + i] = groups[i];
        system[4 * MALI_SYSTEM_GROUP_SIZE + i] = system[4 * MALI_SYSTEM_WHOLE_GROUP + i] = group[i];
        system[4 * MALI_SYSTEM_FIRST_GROUP + i] = 0;
        words[MALI_WORD_PARAMETER + MF_AIR_GRID_PARAM_OFF / 4 + i] = grid ? grid[i] : groups[i] * group[i];
    }
    system[4 * MALI_SYSTEM_GROUP_SIZE + 3] = group[0] * group[1] * group[2];
}
