// SPDX-License-Identifier: MIT
#pragma once
/* What the Astro's own storage (UFS) may be asked. It holds a working system and calibration data that nobody can make again, so there
 * is a list of the commands that only read, a short one of those that change something, and everything else is refused.
 *
 * may_send() and may_change() look at the finished 32 bytes that the storage gets (JEDEC UFS, "UPIU"), not at what a caller says that it wants.
 * Host::issue() in ufs_host.hpp is the only place that hands anything to the storage, and asks them right before. may_change() needs a window:
 * the blocks of macOS's own partitions (ufs_partitions.hpp). There is none unless somebody has named these partitions.
 * Without I/O and without the kernel: ufs_test.cpp goes through every command there is. */
#include <stdint.h>

namespace astro::ufs {

inline constexpr uint32_t kUpiuBytes = 32u;
struct Upiu {
    uint8_t b[kUpiuBytes];
};

enum : uint8_t { kNopOut = 0x00, kCommand = 0x01, kQueryRequest = 0x16, kNopIn = 0x20, kResponse = 0x21, kQueryResponse = 0x36 };
enum : uint8_t { kReadDescriptor = 1, kReadAttribute = 3, kReadFlag = 5, kSetFlag = 6 }; /* 2, 4, 6, 7 and 8 change something */
inline constexpr uint8_t kDeviceInit = 1;                                  /* the flag that tells the storage to start, the only one ever set */
inline constexpr uint8_t kStandardRead = 0x01, kStandardWrite = 0x81;
inline constexpr uint8_t kFromStorage = 0x40, kToStorage = 0x20;           /* flags "R" and "W" */
inline constexpr uint8_t kReportLunsUnit = 0x81;
enum : uint8_t {
    kTestUnitReady = 0x00, kRequestSense = 0x03, kInquiry = 0x12, kReadCapacity10 = 0x25, kRead10 = 0x28, kRead16 = 0x88,
    kServiceActionIn16 = 0x9e, kReportLuns = 0xa0,
    kWrite10 = 0x2a, kSynchronizeCache10 = 0x35
};
inline constexpr uint8_t kReadCapacity16 = 0x10; /* the one service action of 0x9e that is on the list */

constexpr uint32_t be32(const uint8_t *p) noexcept { return uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3]; }
constexpr uint64_t be64(const uint8_t *p) noexcept { return uint64_t{be32(p)} << 32 | be32(p + 4); }
constexpr void put32(uint8_t *p, uint32_t v) noexcept {
    for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> (24 - 8 * i));
}
constexpr void put64(uint8_t *p, uint64_t v) noexcept {
    put32(p, uint32_t(v >> 32));
    put32(p + 4, uint32_t(v));
}
constexpr bool zeros(const uint8_t *p, uint32_t from, uint32_t to) noexcept {
    for (uint32_t i = from; i < to; ++i)
        if (p[i]) return false;
    return true;
}

/* The list */
constexpr bool may_send(const Upiu &u) noexcept {
    const uint8_t *const b = u.b, *const cdb = b + 16;
    if (!zeros(b, 8, 12)) return false; /* no further header, and no data that would go along to the storage */
    switch (b[0]) {
    case kNopOut:
        return !b[1] && !b[2] && zeros(b, 4, kUpiuBytes);
    case kQueryRequest:
        if (b[1] || b[2] || b[4] || b[5] != kStandardRead || b[6] || b[7]) return false;
        if (b[12] != kReadDescriptor && b[12] != kReadAttribute && b[12] != kReadFlag) return false;
        return !b[16] && !b[17] && zeros(b, 20, kUpiuBytes);
    case kCommand:
        break;
    default:
        return false; /* task management, data for the storage, and what is not known */
    }
    if ((b[1] & ~kFromStorage) || !zeros(b, 4, 8)) return false; /* only simple commands of the SCSI set; never towards the storage */
    if (!(b[1] & kFromStorage) && be32(b + 12)) return false;
    /* The units with data are 0 to 0x7f. Of those with a special meaning (RPMB, boot, the storage itself) only the list of units */
    if (b[2] > 0x7f && !(b[2] == kReportLunsUnit && cdb[0] == kReportLuns)) return false;
    switch (cdb[0]) {
    case kTestUnitReady:
        return zeros(cdb, 1, 16);
    case kRequestSense:
        return zeros(cdb, 1, 4) && zeros(cdb, 5, 16);
    case kInquiry:
        return !(cdb[1] & ~1) && zeros(cdb, 5, 16);
    case kReadCapacity10:
        return zeros(cdb, 1, 16);
    case kReportLuns:
        return zeros(cdb, 1, 6) && zeros(cdb, 10, 16);
    case kServiceActionIn16:
        return cdb[1] == kReadCapacity16 && zeros(cdb, 2, 10) && zeros(cdb, 14, 16);
    case kRead10:
        return !cdb[1] && !cdb[6] && zeros(cdb, 9, 16);
    case kRead16:
        return !cdb[1] && !cdb[14] && !cdb[15];
    default:
        return false;
    }
}

/* Where writing is allowed: up to two partitions of one unit, from the first block to before "end". Empty: nowhere */
inline constexpr uint32_t kBlockBytes = 4096u, kSpans = 2u;
struct Span {
    uint64_t first = 0, end = 0;
};
struct Window {
    uint8_t unit = 0xff;
    Span spans[kSpans]{};
    constexpr bool holds(uint8_t in, uint64_t first, uint64_t blocks) const noexcept {
        if (in != unit || in > 0x7f || !blocks) return false;
        for (const Span &s : spans)
            if (first >= s.first && first < s.end && blocks <= s.end - first) return true;
        return false;
    }
    constexpr bool open() const noexcept { return holds(unit, spans[0].first, 1); }
};

/* The list of what changes something. "starting": the link has just been started, and the storage waits for its flag */
constexpr bool may_change(const Upiu &u, const Window &window, bool starting) noexcept {
    const uint8_t *const b = u.b, *const cdb = b + 16;
    if (!zeros(b, 4, 5) || !zeros(b, 6, 12)) return false;
    if (b[0] == kQueryRequest)
        return starting && !b[1] && !b[2] && b[5] == kStandardWrite && b[12] == kSetFlag && b[13] == kDeviceInit && zeros(b, 14, kUpiuBytes);
    if (b[0] != kCommand || b[5] || !window.open()) return false;
    switch (cdb[0]) {
    case kWrite10: {
        const uint32_t blocks = uint32_t{cdb[7]} << 8 | cdb[8];
        return b[1] == kToStorage && !cdb[1] && !cdb[6] && zeros(cdb, 9, 16) && be32(b + 12) == blocks * kBlockBytes && window.holds(b[2], be32(cdb + 2), blocks);
    }
    case kSynchronizeCache10: /* all of the unit */
        return !b[1] && b[2] == window.unit && !be32(b + 12) && zeros(cdb, 1, 16);
    default:
        return false;
    }
}

/* Makers of what is on the lists */
constexpr Upiu nop() noexcept { return {}; }
constexpr Upiu query(uint8_t opcode, uint8_t id, uint8_t index, uint16_t length) noexcept {
    Upiu u{};
    u.b[0] = kQueryRequest;
    u.b[5] = kStandardRead;
    u.b[12] = opcode;
    u.b[13] = id;
    u.b[14] = index;
    u.b[18] = uint8_t(length >> 8);
    u.b[19] = uint8_t(length);
    return u;
}
constexpr Upiu scsi(uint8_t unit, uint8_t opcode, uint32_t bytes) noexcept {
    Upiu u{};
    u.b[0] = kCommand;
    u.b[1] = bytes ? kFromStorage : 0;
    u.b[2] = unit;
    put32(u.b + 12, bytes);
    u.b[16] = opcode;
    return u;
}
constexpr Upiu inquiry(uint8_t unit, uint8_t bytes) noexcept {
    Upiu u = scsi(unit, kInquiry, bytes);
    u.b[16 + 4] = bytes;
    return u;
}
constexpr Upiu read_capacity(uint8_t unit) noexcept {
    Upiu u = scsi(unit, kServiceActionIn16, 32);
    u.b[17] = kReadCapacity16;
    u.b[16 + 13] = 32;
    return u;
}
constexpr Upiu read(uint8_t unit, uint64_t first, uint16_t blocks, uint32_t bytes) noexcept {
    const bool small = first + blocks <= 0xffffffffull;
    Upiu u = scsi(unit, small ? kRead10 : kRead16, bytes);
    if (small) {
        put32(u.b + 16 + 2, uint32_t(first));
        u.b[16 + 7] = uint8_t(blocks >> 8);
        u.b[16 + 8] = uint8_t(blocks);
    } else {
        put64(u.b + 16 + 2, first);
        put32(u.b + 16 + 10, blocks);
    }
    return u;
}

constexpr Upiu write(uint8_t unit, uint32_t first, uint16_t blocks) noexcept {
    Upiu u = scsi(unit, kWrite10, blocks * kBlockBytes);
    u.b[1] = kToStorage;
    put32(u.b + 16 + 2, first);
    u.b[16 + 7] = uint8_t(blocks >> 8);
    u.b[16 + 8] = uint8_t(blocks);
    return u;
}
constexpr Upiu synchronize(uint8_t unit) noexcept { return scsi(unit, kSynchronizeCache10, 0); }
constexpr Upiu start_storage() noexcept {
    Upiu u = query(kSetFlag, kDeviceInit, 0, 0);
    u.b[5] = kStandardWrite;
    return u;
}

static_assert(may_send(nop()) && may_send(query(kReadDescriptor, 0, 0, 255)) && may_send(inquiry(0, 36)) && may_send(read_capacity(2)));
static_assert(may_send(read(2, 0, 1, 4096)) && may_send(read(2, 1ull << 33, 1, 4096)));
static_assert(!may_send(scsi(2, 0x2a, 0)) && !may_send(scsi(2, 0x8a, 0)) && !may_send(scsi(2, 0x42, 0))); /* WRITE(10), WRITE(16), UNMAP */
static_assert(!may_send(scsi(2, 0x04, 0)) && !may_send(scsi(2, 0x1b, 0)) && !may_send(scsi(2, 0x35, 0))); /* FORMAT UNIT, START STOP UNIT, SYNCHRONIZE CACHE */
static_assert(!may_send(scsi(0xc4, 0xa2, 0)) && !may_send(read(0xc4, 0, 1, 4096)));                       /* RPMB */
static_assert(!may_send(query(2, 0, 0, 255)) && !may_send(query(4, 0, 0, 0)) && !may_send(query(6, 6, 0, 0))); /* writes; the last one purges */
static_assert(!may_send(write(2, 100, 1)) && !may_send(synchronize(2)) && !may_send(start_storage()));
inline constexpr Window kExample{2, {{100, 200}, {300, 400}}};
static_assert(may_change(write(2, 100, 100), kExample, false) && may_change(write(2, 399, 1), kExample, false) && may_change(synchronize(2), kExample, false));
static_assert(!may_change(write(2, 99, 1), kExample, false) && !may_change(write(2, 100, 101), kExample, false) && !may_change(write(2, 199, 102), kExample, false));
static_assert(!may_change(write(1, 100, 1), kExample, false) && !may_change(write(2, 100, 0), kExample, false) && !may_change(write(2, 100, 1), Window{}, true));
static_assert(may_change(start_storage(), Window{}, true) && !may_change(start_storage(), kExample, false));

} // namespace astro::ufs
