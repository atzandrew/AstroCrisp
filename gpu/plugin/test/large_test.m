/* SPDX-License-Identifier: MIT */
/* Groups of more threads than the GPU has for a kernel: which of its two programs runs them. With a real kernel (gpu/native/test/shaders/groups.ll), compiled by the real
 * pipelines/, and dispatched by the real encoder, commands/ and resources/. Each finished chain goes through the job check, and each job in it is compared with what
 * the dispatch has to become: program, group size, number of groups, and the words that tell the kernel its real size. Nothing runs here: what the kernel makes
 * of it only the GPU shows (../../native/test/native_groups.c, ../../metal-test). */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* All memory that the GPU has, for the job check */
#include "kernel_access.h"
static enum g57k_result noted_memory(struct g57k *k, uint64_t address, uint64_t bytes, enum g57_kind kind, enum g57_cpu cpu, struct g57_memory_made *made);
#define g57k_memory noted_memory
#include "resources/memory.c"
#include "resources/tables.c"
#undef g57k_memory

#include "check.h"
#include "commands/commands.h"
#include "fake.h"
#include "fake_g57.h"
#include "g57m_objc.h"
#include "g57m_pipeline.h"
#include "genxml/gen_macros.h"
#include "job_check.h"
#include "mali_jobs_private.h"
#include "mali_service.h"
#include "pipelines/classes.h"
#include "pipelines_air.h"
#include "program.h"

static struct job_memory noted[4096];
static uint32_t noted_count;
static pthread_mutex_t noted_lock = PTHREAD_MUTEX_INITIALIZER;
static enum g57k_result noted_memory(struct g57k *k, uint64_t address, uint64_t bytes, enum g57_kind kind, enum g57_cpu cpu, struct g57_memory_made *made) {
    const enum g57k_result r = g57k_memory(k, address, bytes, kind, cpu, made);
    pthread_mutex_lock(&noted_lock);
    if (r == G57K_OK) {
        if (noted_count == ARRAY_SIZE(noted)) abort();
        noted[noted_count++] = (struct job_memory){.gpu = address, .size = bytes, .cpu = (const void *)(uintptr_t)made->cpu, .no_execute = kind != G57_CODE};
    }
    return pthread_mutex_unlock(&noted_lock), r;
}
static const void *host(uint64_t gpu, uint64_t bytes) {
    for (uint32_t i = 0; i < noted_count; i++)
        if (noted[i].cpu && gpu >= noted[i].gpu && gpu + bytes <= noted[i].gpu + noted[i].size) return noted[i].cpu + (gpu - noted[i].gpu);
    return fprintf(stderr, "nothing at %llx\n", (unsigned long long)gpu), abort(), NULL;
}

/* ---- what the stand-in for Metal lacks ---- */

@interface NSObject (Large)
- (id)compiler;
- (id)newComputePipelineStateWithDescriptor:(id)d options:(NSUInteger)o reflection:(id *)r error:(NSError **)e completionHandler:(astro_made)h;
- (void)setComputeFunction:(id)f;
- (void)setMaxTotalThreadsPerThreadgroup:(NSUInteger)n;
- (void)setComputePipelineState:(id)p;
- (void)setBuffer:(id)b offset:(NSUInteger)o atIndex:(NSUInteger)i;
- (void)setBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i;
- (void)setThreadgroupMemoryLength:(NSUInteger)n atIndex:(NSUInteger)i;
- (void)dispatchThreadgroups:(MTLSize)n threadsPerThreadgroup:(MTLSize)g;
- (void)dispatchThreads:(MTLSize)n threadsPerThreadgroup:(MTLSize)g;
@end
@implementation _MTLComputePipelineState (Init)
- (id)initWithDevice:(id)d pipelineStateDescriptor:(id)e { return [super init]; }
@end
@implementation NSObject (Descriptors)
- (BOOL)validateWithDevice:(id)d error:(NSError **)e { return YES; }
- (NSInteger)forwardProgressUsage { return 0; }
@end
@interface Code : NSData { @public struct air air; }
@end
@implementation Code
- (const void *)bytes { return air.data; }
- (NSUInteger)length { return air.size; }
@end
@interface Function : NSObject { @public const char *name; Code *code; }
@end
@implementation Function
- (NSString *)name { return [NSString stringWithUTF8String:name]; }
- (NSUInteger)functionType { return MTLFunctionTypeKernel; }
- (NSUInteger)patchType { return 0; }
- (NSData *)bitcodeData { return code; }
- (NSData *)reflectionData { return nil; }
@end

/* ---- the jobs ---- */

static id device, queue;
static unsigned jobs_seen, large_seen;
/* The words of a job, as its function finds them. False: it doesn't look at this one */
static bool word(const struct mali_function *f, uint64_t fau, unsigned which, uint32_t *v) {
    const uint32_t *const registers = host(fau, 4 * f->bindings.registers);
    uint64_t more = 0;
    for (unsigned i = 0; i < f->bindings.registers; i++) {
        if (f->bindings.in_register[i] == which) return *v = registers[i], true;
        if (f->bindings.in_register[i] == MALI_WORD_MORE) more |= registers[i];
        if (f->bindings.in_register[i] == MALI_WORD_MORE + 1) more |= (uint64_t)registers[i] << 32;
    }
    for (unsigned i = 0; i < f->bindings.more; i++) if (f->bindings.in_memory[i] == which) return *v = ((const uint32_t *)host(more, 4 * f->bindings.more))[i], true;
    return false;
}
static void nothing(uint64_t argument, void *(*at)(uint64_t gpu, uint64_t bytes, bool writes)) {}

/* One dispatch: 'n' counts groups, or threads if 'uneven' */
static void dispatch(id pipeline, MTLSize n, MTLSize size, bool uneven) {
    const struct g57m_compute_pipeline *const p = [pipeline astroComputePipeline];
    const uint32_t whole[3] = {size.width, size.height, size.depth}, count[3] = {n.width, n.height, n.depth};
    char name[120];
    snprintf(name, sizeof(name), "%s, %u x %u x %u in groups of %u x %u x %u", uneven ? "threads" : "groups", count[0], count[1], count[2], whole[0], whole[1], whole[2]);
    const uint32_t stay[2] = {1000, 3};
    id b = [queue commandBuffer], e = [b computeCommandEncoder], out = [[device newBufferWithLength:4 << 20 options:0] autorelease];
    [e setComputePipelineState:pipeline], [e setBuffer:out offset:0 atIndex:0], [e setBytes:stay length:8 atIndex:1];
    [e setThreadgroupMemoryLength:4096 atIndex:0], [e setThreadgroupMemoryLength:4096 atIndex:5];
    uneven ? [e dispatchThreads:n threadsPerThreadgroup:size] : [e dispatchThreadgroups:n threadsPerThreadgroup:size];
    [e endEncoding];

    struct g57m_commands *const c = [b astroCommands];
    const struct mali_gpu *const gpu = g57m_gpu(astro_device(device));
    const struct job_gpu cores = {.threads = gpu->threads, .group_threads = gpu->group_threads, .cores = gpu->core_range};
    bool found[8] = {false};
    unsigned jobs = 0;
    for (uint32_t u = 0; u < c->unit.count; u++) {
        struct g57_item *const item = &VEC(c->unit, struct g57m_part_unit)[u].item;
        if (!item->first) continue;
        char why[400];
        struct job_counts counts = {0};
        CHECK(job_check(&cores, noted, noted_count, item->first, false, &counts, why, sizeof(why)), "%s: %s", name, why);
        for (uint64_t at = item->first; at;) {
            const void *const job = host(at, 128);
            pan_unpack((const struct mali_job_header_packed *)job, JOB_HEADER, h);
            at = h.next;
            if (h.type != MALI_JOB_TYPE_COMPUTE) continue;
            pan_section_unpack(job, COMPUTE_JOB, PAYLOAD, x);
            const bool large = p->combined.descriptor && x.compute.shader == p->combined.descriptor;
            CHECK(large || x.compute.shader == p->program.descriptor, "%s: a program that isn't this kernel's", name);
            const struct mali_function *const f = large ? p->combined.function : p->program.function;
            uint32_t real[4] = {0}, first[3] = {0}, asked[3] = {0};
            bool told = true, edge = false;
            for (unsigned i = 0; i < 3; i++) {
                told &= word(f, x.compute.fau, MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_GROUP_SIZE + i, &real[i]);
                told &= word(f, x.compute.fau, MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_WHOLE_GROUP + i, &asked[i]);
                edge |= !word(f, x.compute.fau, MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_FIRST_GROUP + i, &first[i]);
            }
            CHECK(told && !edge, "%s: the kernel doesn't look at its size", name);
            CHECK(!memcmp(asked, whole, 12), "%s: a size of %u x %u x %u was asked for, says the job", name, asked[0], asked[1], asked[2]);
            /* which of the up to 8 parts of the grid this is, by where it begins */
            unsigned k = 0;
            for (unsigned i = 0; i < 3; i++) if (first[i] || (uneven && count[i] < whole[i])) k |= 1u << i;
            CHECK(!found[k], "%s: part %u twice", name, k);
            found[k] = true, jobs++;
            const uint32_t groups[3] = {x.workgroup_count_x, x.workgroup_count_y, x.workgroup_count_z}, group[3] = {x.workgroup_size_x, x.workgroup_size_y, x.workgroup_size_z};
            uint32_t want[3], threads = 1;
            for (unsigned i = 0; i < 3; i++) {
                const bool last = k >> i & 1;
                want[i] = last ? count[i] % whole[i] : whole[i], threads *= want[i];
                CHECK(first[i] == (last ? count[i] / whole[i] : 0) && groups[i] == (last ? 1 : uneven ? count[i] / whole[i] : count[i]), "%s, part %u: %u groups from %u on along axis %u", name, k, groups[i], first[i], i);
            }
            CHECK(!memcmp(real, want, 12), "%s, part %u: the kernel is told %u x %u x %u threads, not %u x %u x %u", name, k, real[0], real[1], real[2], want[0], want[1], want[2]);
            CHECK(!word(f, x.compute.fau, MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_GROUP_SIZE + 3, &real[3]) || real[3] == threads, "%s, part %u: %u threads in all, not %u", name, k, real[3], threads);
            CHECK(large == (threads > p->plain_threads), "%s, part %u: %u threads run the %s program, and the plain one can do %u", name, k, threads, large ? "large" : "plain", p->plain_threads);
            const uint32_t *const hardware = large ? (const uint32_t[3]){256, 1, 1} : want;
            CHECK(!memcmp(group, hardware, 12), "%s, part %u: the hardware's groups are %u x %u x %u, not %u x %u x %u", name, k, group[0], group[1], group[2], hardware[0], hardware[1], hardware[2]);
            jobs_seen++, large_seen += large;
        }
        /* Nobody can run it here: a job that does nothing takes its place */
        const struct mali_ptr none = mali_take(&g57m_commands_blocks(c, G57M_JOBS)->pool, 128, 128);
        uint32_t *const w = memset(none.cpu, 0, 128);
        const fake_g57_job run = nothing;
        w[4] = 127 << 1, memcpy(w + 8, &run, 8), item->first = none.gpu;
    }
    unsigned parts = 1;
    for (unsigned i = 0; i < 3 && uneven; i++) parts *= (count[i] >= whole[i]) + (count[i] % whole[i] != 0);
    CHECK(jobs == parts, "%s: %u jobs, not %u", name, jobs, parts);
    [b commit], [b waitUntilCompleted];
    CHECK([b status] == 4, "%s: %s", name, [[[b error] localizedDescription] UTF8String]);
}

/* The kernel 'groups' with 30 numbers more, which each thread reads before the barrier and writes behind it. With what else there is they don't fit into 32 registers, however good the
 * compiler is, so the plain program has half of the GPU's threads */
static struct air wide(void) {
    FILE *const f = fopen("/ac/gpu/native/test/shaders/groups.ll", "rb");
    static char text[1 << 18], to[1 << 19];
    if (!f) perror("groups.ll"), exit(2);
    text[fread(text, 1, sizeof(text) - 1, f)] = 0, fclose(f);
    const char *const begin = strstr(text, "define void @groups("), *const barrier = begin ? strstr(begin, "  tail call void @air.wg.barrier(") : NULL, *const behind = barrier ? strchr(barrier, '\n') + 1 : NULL;
    if (!behind) fprintf(stderr, "groups.ll isn't what it was\n"), exit(2);
    size_t n = (size_t)(barrier - text);
    memcpy(to, text, n);
    for (unsigned i = 0; i < 30; i++)
        n += (size_t)sprintf(to + n, "  %%wa%u = mul i32 %%i, %u\n  %%wb%u = add i32 %%wa%u, %u\n  %%wc%u = zext i32 %%wb%u to i64\n  %%wd%u = getelementptr i32, ptr addrspace(1) %%out, i64 %%wc%u\n  %%we%u = load i32, ptr addrspace(1) %%wd%u, align 4\n",
                             i, i + 3, i, i, 7 * i + 1, i, i, i, i, i, i);
    memcpy(to + n, barrier, (size_t)(behind - barrier)), n += (size_t)(behind - barrier);
    for (unsigned i = 0; i < 30; i++) n += (size_t)sprintf(to + n, "  store i32 %%we%u, ptr addrspace(1) %%wd%u, align 4\n", i, (i + 1) % 30);
    return strcpy(to + n, behind), air_of_text(to, "groups, wide");
}
static void kernel(const char *name, struct air air, uint32_t plain) {
    Function *const f = [[Function new] autorelease];
    f->name = name, f->code = [[Code new] autorelease], f->code->air = air;
    id d = [[objc_getClass("MTLComputePipelineDescriptor") new] autorelease];
    NSError *error = nil;
    [d setComputeFunction:f], [d setMaxTotalThreadsPerThreadgroup:1024];
    id const o = [[[device compiler] newComputePipelineStateWithDescriptor:d options:0 reflection:NULL error:&error completionHandler:NULL] autorelease];
    CHECK(o, "%s: %s", name, [[error localizedDescription] UTF8String]);
    if (!o) return;
    const struct g57m_compute_pipeline *const p = [o astroComputePipeline];
    CHECK(p->max_threads == 1024 && p->plain_threads == plain && p->combined.descriptor, "%s: at most %u threads, %u in the plain program", name, p->max_threads, p->plain_threads);
    const MTLSize few = {3, 2, 1};
    for (uint32_t n = plain; n <= plain + 1; n++) { /* the last that fits, and the first that doesn't */
        dispatch(o, few, (MTLSize){n, 1, 1}, false);
        dispatch(o, (MTLSize){2 * n + n / 3, 1, 1}, (MTLSize){n, 1, 1}, true);
        dispatch(o, (MTLSize){2 * n + n - 1, 2, 1}, (MTLSize){n, 1, 1}, true);
    }
    dispatch(o, few, (MTLSize){16, plain / 16, 1}, false), dispatch(o, (MTLSize){37, plain / 16 + 3, 1}, (MTLSize){16, plain / 16, 1}, true);
    dispatch(o, few, (MTLSize){1024, 1, 1}, false), dispatch(o, few, (MTLSize){32, 32, 1}, false), dispatch(o, few, (MTLSize){8, 8, 16}, false);
    dispatch(o, (MTLSize){2048 + 300, 1, 1}, (MTLSize){1024, 1, 1}, true);
    dispatch(o, (MTLSize){84, 74, 1}, (MTLSize){32, 32, 1}, true);   /* edges of 640, 320 and 200 threads: both programs in one dispatch */
    dispatch(o, (MTLSize){20, 30, 1}, (MTLSize){32, 32, 1}, true);   /* only an edge */
    dispatch(o, (MTLSize){21, 19, 37}, (MTLSize){8, 8, 16}, true);   /* all 8 parts */
}

int main(void) {
    void *const pool = objc_autoreleasePoolPush();
    job_check_growing_tables = true;
    device = [[AstroG57Device alloc] initWithAcceleratorPort:0];
    if (!device) return fprintf(stderr, "no device\n"), 1;
    queue = [device newCommandQueue];
    const struct air air = air_of_file("groups"), more = wide();
    kernel("groups", more, 256);
    kernel("groups", air, 512);
    CHECK(large_seen && large_seen < jobs_seen);
    [queue release], objc_autoreleasePoolPop(pool);
    fake_idle(), [device release], fake_idle(), free(air.data), free(more.data);
    printf("%u jobs, %u of the large program, ", jobs_seen, large_seen);
    return check_end("large groups") || fake_wrongs();
}
