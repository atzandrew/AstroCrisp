// SPDX-License-Identifier: MIT
#pragma once
/* Where macOS may write on the Astro's own storage: its own partitions, named by their unique numbers, and nothing else.
 *
 * The storage also holds the boot loaders, calibration data that nobody can make again, and Debian. So find_own() believes nothing: both copies of
 * the partition table have to be whole and say the same, no partition may overlap another one, and the ones that are named have to be of Apple's types.
 * Anything odd means that there is no place to write. Without I/O and without the kernel, for ufs_test.cpp. */
#include "ufs_command.hpp"

namespace astro::ufs {

inline constexpr uint32_t kTableBlocks = 5u; /* the header, and 128 entries of 128 bytes */
inline constexpr uint32_t kSpareBlocks = 8u; /* the second copy is within the unit's last eight: its header in the last one, its entries where that says */
inline constexpr uint32_t kSpareBytes = kSpareBlocks * kBlockBytes;
inline constexpr uint32_t kTableBytes = kTableBlocks * kBlockBytes, kEntries = 128u, kEntryBytes = 128u;

struct Guid {
    uint8_t b[16];
};
constexpr bool same(const uint8_t *a, const uint8_t *b, uint32_t n) noexcept {
    for (uint32_t i = 0; i < n; ++i)
        if (a[i] != b[i]) return false;
    return true;
}
/* As they are on the disk. 7C3457EF-0000-11AA-AA11-00306543ECAC (APFS) and 69646961-6700-11AA-AA11-00306543ECAC (what a Mac's boot loader keeps) */
inline constexpr Guid kApfs{{0xef, 0x57, 0x34, 0x7c, 0, 0, 0xaa, 0x11, 0xaa, 0x11, 0, 0x30, 0x65, 0x43, 0xec, 0xac}};
inline constexpr Guid kSystemContainer{{0x61, 0x69, 0x64, 0x69, 0, 0x67, 0xaa, 0x11, 0xaa, 0x11, 0, 0x30, 0x65, 0x43, 0xec, 0xac}};

constexpr uint32_t le32(const uint8_t *p) noexcept { return uint32_t{p[3]} << 24 | uint32_t{p[2]} << 16 | uint32_t{p[1]} << 8 | p[0]; }
constexpr uint64_t le64(const uint8_t *p) noexcept { return uint64_t{le32(p + 4)} << 32 | le32(p); }
constexpr uint32_t crc32(const uint8_t *p, uint32_t bytes, uint32_t hole = ~0u) noexcept { /* four bytes from "hole" on count as 0 */
    uint32_t crc = ~0u;
    for (uint32_t i = 0; i < bytes; ++i) {
        crc ^= i >= hole && i - hole < 4u ? 0u : p[i];
        for (int k = 0; k < 8; ++k) crc = crc >> 1 ^ (crc & 1u ? 0xedb88320u : 0u);
    }
    return ~crc;
}

/* A header, with its entries, at the place that it names */
constexpr bool good_header(const uint8_t *h, const uint8_t *entries, uint64_t at, uint64_t other, uint64_t entries_at) noexcept {
    constexpr uint8_t mark[8] = {'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T'};
    return same(h, mark, 8) && le32(h + 8) == 0x10000u && le32(h + 12) == 92u && le32(h + 16) == crc32(h, 92u, 16u) && le64(h + 24) == at &&
           le64(h + 32) == other && le64(h + 72) == entries_at && le32(h + 80) == kEntries && le32(h + 84) == kEntryBytes &&
           le32(h + 88) == crc32(entries, kEntries * kEntryBytes);
}

/* first: the blocks 1 to 5 of the unit. last: its last eight. Null and the window, or why there is none */
constexpr const char *find_own(const uint8_t *first, const uint8_t *last, uint64_t blocks, uint8_t unit, const Guid *wanted, uint32_t count, Window &window) noexcept {
    window = {};
    if (!count || count > kSpans) return "no partitions are named";
    if (count == 2u && same(wanted[0].b, wanted[1].b, 16)) return "a partition is named twice";
    if (blocks < 64u || unit > 0x7fu) return "not a disk";
    const uint8_t *const entries = first + kBlockBytes, *const spare = last + (kSpareBlocks - 1u) * kBlockBytes;
    const uint64_t spare_at = le64(spare + 72);
    if (!good_header(first, entries, 1u, blocks - 1u, 2u)) return "the partition table is damaged";
    if (spare_at < blocks - kSpareBlocks || spare_at > blocks - kTableBlocks) return "the partition table's second copy is not at the end";
    const uint8_t *const spare_entries = last + (spare_at - (blocks - kSpareBlocks)) * kBlockBytes;
    if (!good_header(spare, spare_entries, blocks - 1u, 1u, spare_at)) return "the partition table's second copy is damaged";
    if (!same(entries, spare_entries, kEntries * kEntryBytes) || !same(first + 40, spare + 40, 32)) return "the two partition tables differ";
    Window found{};
    found.unit = unit;
    uint32_t matched = 0;
    for (uint32_t i = 0; i < kEntries; ++i) {
        const uint8_t *const e = entries + i * kEntryBytes;
        if (zeros(e, 0, 16)) continue;
        const uint64_t from = le64(e + 32), to = le64(e + 40);
        if (from < 1u + kTableBlocks || to < from || to >= spare_at) return "a partition is outside of the disk";
        for (uint32_t k = 0; k < i; ++k) {
            const uint8_t *const o = entries + k * kEntryBytes;
            if (zeros(o, 0, 16)) continue;
            if (from <= le64(o + 40) && le64(o + 32) <= to) return "two partitions overlap";
            if (same(e + 16, o + 16, 16)) return "two partitions have the same number";
        }
        for (uint32_t k = 0; k < count; ++k) {
            if (!same(e + 16, wanted[k].b, 16)) continue;
            if (!same(e, kApfs.b, 16) && !same(e, kSystemContainer.b, 16)) return "a partition that is named is not one of Apple's types";
            found.spans[k] = {from, to + 1u};
            ++matched;
        }
    }
    if (matched != count) return "a partition that is named is not there";
    window = found;
    return nullptr;
}

} // namespace astro::ufs
