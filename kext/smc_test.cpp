// SPDX-License-Identifier: MIT
/* c++ -std=c++20 -O1 -fsanitize=address,undefined -o /tmp/smc_test smc_test.cpp && /tmp/smc_test */
#include "smc_calls.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>

using namespace astro::smc;

int main() {
    int bad = 0;
    const auto check = [&](bool good, const char *what) {
        if (!good) ++bad, std::printf("WRONG: %s\n", what);
    };
    for (int32_t milli = -300000; milli <= 300000; ++milli) {
        const uint32_t bits = float_bits(milli);
        float is;
        std::memcpy(&is, &bits, 4);
        if (std::fabs(double(is) - milli / 1000.0) > std::fabs(milli / 1000.0) * 1.2e-7) { check(false, "float_bits"); break; }
    }
    const Key keys[] = {{name("Tp01"), 0u}, {name("Tg05"), 1u}};
    const Read read = [](uint32_t sensor, int32_t &milli) { return milli = 42500, sensor == 0u; };
    const auto ask = [&](uint8_t command, uint32_t key, uint32_t index) {
        Call in{};
        in.command = command, in.key = key, in.index = index;
        return answer(in, keys, 2u, read);
    };
    /* As PerfPowerServices does it */
    uint32_t n = 0u;
    while (n < 100u && ask(kKeyAt, 0u, n).result != kEnd) ++n;
    check(n == 3u, "the list ends after its keys");
    check(ask(kKeyAt, 0u, ~0u).result == kEnd, "far behind the end");
    const Call count = ask(kReadKey, kCount, 0u);
    check(count.result == kGood && count.bytes[3] == 3u && !count.bytes[0], "#KEY, the highest byte first");
    check(ask(kDescribe, name("Tg05"), 0u).type == kFloat, "describe");
    const Call warm = ask(kReadKey, name("Tp01"), 0u);
    float is;
    std::memcpy(&is, warm.bytes, 4);
    check(warm.result == kGood && is == 42.5f, "a temperature");
    check(ask(kReadKey, name("Tg05"), 0u).result == kNoKey, "a sensor without a value");
    for (const uint8_t command : {0, 6, 10, 12, 17, 255}) check(ask(command, name("Tp01"), 0u).result == kNoKey, "other commands");
    check(ask(kKeyCount, 0u, 0u).index == 3u, "the number of keys");
    /* Both sizes, and in the same memory, as nobody promises that they are two */
    for (const uint32_t size : {80u, 168u}) {
        unsigned char call[176];
        std::memset(call, 0xaa, sizeof(call));
        Call in{};
        in.command = kReadKey, in.key = name("Tp01");
        std::memcpy(call, &in, sizeof(in));
        check(answer(call, call, size, keys, 2u, read), "a call");
        std::memcpy(&is, call + 48, 4);
        check(!call[40] && is == 42.5f, "its answer");
        bool clean = true;
        for (uint32_t i = 52u; i < sizeof(call); ++i)
            clean &= call[i] == (i < size ? 0u : 0xaau);
        check(clean, "nothing else in the answer, nothing behind it");
        for (const uint32_t wrong : {0u, 79u, 81u, 167u, 169u}) check(!answer(call, call, wrong, keys, 2u, read), "other sizes");
    }
    std::printf(bad ? "%d wrong\n" : "all right\n", bad);
    return bad != 0;
}
