// SPDX-License-Identifier: MIT
/* What a chain of jobs is about to do, for the profiler (gpu/profile): it reads the descriptors that the program has written, and
 * changes nothing. Their layout is that of Mesa's src/panfrost/genxml/v9.xml (MIT). Every address comes from the program, so
 * all reads go through `read(address, bytes)`, which returns null for what is not the program's own. */
#pragma once
#include <stdint.h>

namespace astro::gpu {

/* note(kind, a, b, c, d): 0 a pass, 1 where it goes, 2 a draw, 3 what the draw reads, 4 a compute job */
template <class Read, class Note> void look_into(uint64_t head, Read read, Note note) noexcept {
    const auto pair = [](uint32_t low, uint32_t high) { return uint64_t{high} << 32 | low; };
    const auto words = [&](uint64_t at, uint32_t bytes) { return static_cast<const volatile uint32_t *>(read(at, bytes)); };
    const auto shader = [&](const volatile uint32_t *env) { /* its code: the same for all draws with this shader */
        const auto *program = words(pair(env[10], env[11]), 32u);
        return program ? pair(program[2], program[3]) : 0u;
    };
    const auto sources = [&](const volatile uint32_t *env) {
        const uint64_t table = pair(env[8], env[9]);
        const auto *t = words(table & ~63ull, 5u * 16u);
        if (!t || (table & 63u) < 5u) return;
        const auto *entry = t + 4u * 4u; /* PAN_TABLE_TEXTURE */
        const uint32_t n = entry[2] / 32u;
        for (uint32_t i = 0u; i < n && i < 6u; ++i) {
            const auto *texture = words((pair(entry[0], entry[1]) & 0xffffffffffffffull) + i * 32u, 32u);
            if (!texture || (texture[0] & 15u) != 2u) continue;
            const auto *plane = words(pair(texture[4], texture[5]), 32u);
            note(3u, texture[0], texture[1], plane ? pair(plane[0], plane[4]) : 0u, plane ? pair(plane[2], plane[3]) : 0u);
        }
    };
    for (uint32_t jobs = 0u; head && jobs < 64u; ++jobs) {
        const auto *job = words(head, 32u);
        if (!job) return;
        const uint32_t type = job[4] >> 1 & 127u;
        const uint64_t next = pair(job[6], job[7]);
        if (type == 9u) {
            const auto *f = words(head + 32u, 32u);
            const uint64_t at = f ? pair(f[2], f[3]) & ~63ull : 0u;
            const auto *fb = f ? words(at, 128u) : nullptr;
            if (!fb) return;
            const auto *rt = words(at + 128u + (fb[12] >> 21 & 1u ? 64u : 0u), 64u);
            note(0u, pair(fb[8], fb[0]), pair(f[0], f[1]), pair(fb[11], fb[12]), rt ? pair(rt[0], rt[1]) : 0u);
            if (rt) note(1u, pair(rt[8], rt[9]), rt[10], 0u, 0u);
        } else if (type == 11u) {
            const auto *draw = words(head, 384u);
            if (!draw) return;
            const auto *dcd = draw + 32, *env = dcd + 16;
            note(2u, pair(draw[26], draw[27]), pair(draw[11], dcd[0]), shader(env), pair(draw[12], dcd[1]));
            sources(env);
        } else if (type == 4u) {
            const auto *c = words(head + 32u, 96u);
            if (!c) return;
            note(4u, pair(c[0], c[2]), pair(c[3], c[4]), shader(c + 8), 0u);
            sources(c + 8);
        }
        head = next;
    }
}

} // namespace astro::gpu
