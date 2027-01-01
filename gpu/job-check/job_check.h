/* Reads a finished chain of jobs as the Mali-G57 (Valhall v9, job manager) will read it, and says what is wrong with it.
 * It knows the hardware's layout and the memory the jobs may use, and nothing of the driver that wrote them. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct job_memory {
    uint64_t gpu, size;
    const uint8_t *cpu; /* NULL: cannot be read here. Only its bounds count then */
    bool no_execute;
    bool unlisted; /* the submit call did not name it. panfrost has it in its tables all the same, but nothing keeps it there until the job is done */
};
struct job_gpu {
    uint32_t threads;       /* a core */
    uint32_t group_threads; /* the most in a workgroup */
    uint32_t cores;         /* the highest core number + 1: 19 for a mask of 0x50005 */
};
struct job_counts { uint32_t jobs, compute, draws, fragment, unlisted /* uses of such memory */; };

/* A test whose jobs name tables in full while their memory comes piece by piece sets this at its start. Otherwise all of a table has to be there */
extern bool job_check_growing_tables;
/* True if nothing is wrong. Otherwise 'why' has the first fault and where it is */
bool job_check(const struct job_gpu *gpu, const struct job_memory *memory, size_t memories, uint64_t chain, bool fragment, struct job_counts *counts,
               char *why, size_t size);
