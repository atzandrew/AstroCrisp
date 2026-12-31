// SPDX-License-Identifier: MIT
/* What macOS's libSMC sends to the AppleSMC service, and the answers. No macOS in here, so smc_test.cpp can run it on the computer.
 * The layout and the numbers are those that Malum's smc_keys.hpp has found out. */
#pragma once
#include "astro_smc.hpp"

namespace astro::smc {

struct Call {
    uint32_t key;
    uint8_t unused0[24];
    uint32_t size, type;
    uint8_t attributes, unused1[3];
    uint8_t result, status, command, unused2;
    uint32_t index;
    uint8_t bytes[32];
};
static_assert(sizeof(Call) == 80u && __builtin_offsetof(Call, size) == 28u && __builtin_offsetof(Call, result) == 40u && __builtin_offsetof(Call, index) == 44u);

enum : uint8_t { kReadKey = 5u, kKeyCount = 7u, kKeyAt = 8u, kDescribe = 9u };
inline constexpr uint32_t kLongCall = 168u; /* the same with room for longer values, of which there are none here */
/* kEnd is important: libSMC knows the end of the list by it alone, and PerfPowerServices looks for the end */
enum : uint8_t { kGood = 0u, kNoKey = 0x84u, kEnd = 0xb8u };
inline constexpr uint32_t kCount = name("#KEY"), kInteger = name("ui32"), kFloat = name("flt ");
inline constexpr uint8_t kReadable = 0x80u;

/* The bits of the float for so many thousandths. The kernel does not calculate with floats */
constexpr uint32_t float_bits(int32_t milli) noexcept {
    if (!milli) return 0u;
    const uint64_t size = milli < 0 ? uint64_t(-int64_t{milli}) : uint64_t(milli);
    const uint64_t fixed = (size << 32) / 1000u; /* 32 binary places; at least 2^22, below 2^54 */
    const int top = 63 - __builtin_clzll(fixed);
    const uint64_t rounded = top > 23 ? (fixed + (1ull << (top - 24))) >> (top - 23) : fixed << (23 - top);
    return (milli < 0 ? 1u << 31 : 0u) | ((uint32_t(top - 32 + 127 - 1) << 23) + uint32_t(rounded)); /* rounded has the leading one */
}

constexpr Call answer(const Call &in, const Key *keys, uint32_t count, Read read) noexcept {
    Call out{};
    out.result = kNoKey;
    const auto put = [&out](uint32_t value, bool big) noexcept {
        for (uint32_t i = 0u; i < 4u; ++i)
            out.bytes[i] = uint8_t(value >> 8u * (big ? 3u - i : i));
    };
    if (in.command == kKeyCount) {
        out.index = count + 1u; /* the number has a name itself */
        out.result = kGood;
        return out;
    }
    if (in.command == kKeyAt) {
        if (in.index > count) {
            out.result = kEnd;
        } else {
            out.key = in.index ? keys[in.index - 1u].name : kCount;
            out.result = kGood;
        }
        return out;
    }
    if (in.command != kReadKey && in.command != kDescribe) return out; /* nothing here can be written */
    const Key *key = nullptr;
    for (uint32_t i = 0u; i < count && !key; ++i)
        if (keys[i].name == in.key) key = &keys[i];
    if (!key && in.key != kCount) return out;
    out.key = in.key;
    if (in.command == kDescribe) {
        out.size = 4u;
        out.type = key ? kFloat : kInteger;
        out.attributes = kReadable;
    } else if (!key) {
        put(count + 1u, true);
    } else {
        int32_t milli = 0;
        if (!read(key->sensor, milli)) return out;
        put(float_bits(milli), false);
    }
    out.result = kGood;
    return out;
}

/* For AppleSMCClient, whose `from` and `to` have `size` bytes. False: no such call */
inline bool answer(const void *from, void *to, uint32_t size, const Key *keys, uint32_t count, Read read) noexcept {
    if (!from || !to || (size != sizeof(Call) && size != kLongCall)) return false;
    Call in;
    __builtin_memcpy(&in, from, sizeof(in));
    const Call out = answer(in, keys, count, read);
    __builtin_memset(to, 0, size);
    __builtin_memcpy(to, &out, sizeof(out));
    return true;
}

} // namespace astro::smc
