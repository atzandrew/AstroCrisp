#!/usr/bin/env python3
"""say_why.py METAL OUT: copies of those of Malum's files that log why the GPU does not draw something. There are ways to fail without a word, and a window
server whose every picture fails looks almost the same as one that works."""
import re
import sys
from pathlib import Path

SAY = '''
static void say_why(const char *what, long a, long b, long c) {
    static _Atomic unsigned said;
    const unsigned n = atomic_fetch_add(&said, 1u);
    if (n < 40u || !(n % 1000u)) os_log_error(OS_LOG_DEFAULT, "[astro:gpu] %{public}s: %ld %ld %ld (message %u)", what, a, b, c, n);
}
'''
CHANGES = {
    "mali_gallium_queue.c": (
        ("    g_q.started = pthread_create(", "    say_why(\"the GPU's queue starts, and messages like this one get through\", getpid(), 0, 0);\n    g_q.started = pthread_create("),
        ("        job->fence && ctx->screen->fence_finish(ctx->screen, NULL, job->fence, MALI_FENCE_NS);\n",
         "        job->fence && ctx->screen->fence_finish(ctx->screen, NULL, job->fence, MALI_FENCE_NS);\n    const int job_was_lost = job->lost, fence_was_lost = job->fence ? malum_drm_syncobj_lost(job->fence->syncobj) : -1;\n"),
        ("    if (malum_drm_check_submission(0) == -ETIMEDOUT) ctx->undrained = true;\n",
         "    const int left = malum_drm_check_submission(0);\n    say_why(\"job lost: signaled, lost at the start * 10 + fence, what is left\", signaled, job_was_lost * 10 + fence_was_lost, left);\n    if (left == -ETIMEDOUT) ctx->undrained = true;\n"),
        ("        if (!ctx->initialized || ctx->failed || s->overflow) break;\n",
         "        if (!ctx->initialized || ctx->failed || s->overflow) {\n            say_why(\"nothing is drawn any more: ready, failed, too many buffers\", ctx->initialized, ctx->failed, s->overflow);\n            break;\n        }\n"),
        ("(unsigned)(deadline - now)))\n                return false;\n",
         "(unsigned)(deadline - now))) {\n                say_why(\"another program does not finish its surface: how many, first\", count, count ? sids[0] : 0, 0);\n                return false;\n            }\n"),
        ("        mali_queue_cancel(ctx, job);\n        break;\n",
         "        say_why(\"surfaces or caches: errno, writes begun, writes wanted\", errno, s->write_sid_done, s->write_sid_count);\n        say_why(\"  waits, cleans done, cleans wanted\", s->wait_sid_count, s->pre_clean_done, s->pre_clean_count);\n        mali_queue_cancel(ctx, job);\n        break;\n"),
    ),
    "mali_gallium_render.c": (
        ("            snprintf(err, err_size, \"missing or separate depth/stencil storage\");\n",
         "            snprintf(err, err_size, \"missing or separate depth/stencil storage\");\n        say_why(err && err_size ? err : \"a pass that cannot be drawn\", pass->item_count, pass->desc.color[0].pixel_format, pass->ticket != NULL);\n"),
        ("    const int result = mali_gpu_call(replay_sync, &s);\n",
         "    const int result = mali_gpu_call(replay_sync, &s);\n    if (!result) say_why(err && err_size ? err : \"a pass was not drawn\", 0, 0, ticket != NULL);\n"),
    ),
    "mali_gallium_submit.c": (
        ("        if (malum_drm_bo_sync(s->post_inv_bo[i], 0u, 0u, MALUM_MALI_SYNC_INV_FOR_CPU)) ok = false;\n",
         "        if (malum_drm_bo_sync(s->post_inv_bo[i], 0u, 0u, MALUM_MALI_SYNC_INV_FOR_CPU)) say_why(\"after a job: a buffer cannot be made visible: buffer, errno\", s->post_inv_bo[i], errno, 0), ok = false;\n"),
        ("        if (malum_drm_surface_writing(s->write_sids[--s->write_sid_done], 0)) ok = false;\n",
         "        if (malum_drm_surface_writing(s->write_sids[--s->write_sid_done], 0)) say_why(\"after a job: the end of a surface's writing: surface, errno\", s->write_sids[s->write_sid_done], errno, 0), ok = false;\n"),
        ("    if (ctx->undrained) {\n", "    if (ctx->undrained) {\n        say_why(\"lost work is still running: nothing is drawn any more\", 0, 0, 0);\n"),
    ),
    "mali_gallium_worker.c": (),
    "mali_gallium_compute.c": (
        ("    if (!ok) mfcs_log_failure(error);\n",
         "    if (!ok) {\n        char why[480];\n        snprintf(why, sizeof(why), \"kernel %s: %s; threads in a group\", d->pipeline->name, error);\n        say_why(why, d->threads[0], d->threads[1], d->threads[2]);\n        mfcs_log_failure(error);\n    }\n"),
        ("    if (malum_drm_bo_sync(handle, 0u, 0u, MALUM_MALI_SYNC_CLEAN_FOR_GPU)) {\n",
         "    if (malum_drm_bo_sync(handle, 0u, 0u, MALUM_MALI_SYNC_CLEAN_FOR_GPU)) {\n        os_log_error(OS_LOG_DEFAULT, \"[astro:gpu] a program's buffer %u cannot be cleaned, error %d: nothing is drawn any more\", handle, errno);\n"),
    ),
}
metal, out = map(Path, sys.argv[1:])
for name, changes in CHANGES.items():
    text = (metal / name).read_text()
    for old, new in changes:
        if text.count(old) != 1:
            sys.exit(f"{name} has changed: {old.strip()[:60]!r} is there {text.count(old)} times")
        text = text.replace(old, new)
    text = re.sub(r"__atomic_store_n\(&[\w>.-]*ticket->failed, 1u, __ATOMIC_RELEASE\)", lambda m: f'(say_why("a picture fails: line of {name}", __LINE__, 0, 0), {m[0]})', text)
    text = re.sub(r"mali_queue_resolved\((.*?ticket), false\)", lambda m: f'(say_why("a command fails: line of {name}", __LINE__, 0, 0), {m[0]})', text)
    # After the last #include: other names of the headers may depend on what comes first
    lines = text.split("\n")
    last = max(i for i, line in enumerate(lines) if line.startswith("#include"))
    text = "\n".join(lines[:last + 1] + [f"#include <{h}>" for h in ("errno.h", "stdatomic.h", "unistd.h", "os/log.h")] + [SAY] + lines[last + 1:])
    (out / name).write_text(text)
