// SPDX-License-Identifier: MIT
/* clang++ -std=c++20 -Wall -Wextra -Werror kext/watchdog_test.cpp -o build/watchdog_test && build/watchdog_test */
#include "watchdog.hpp"
#include <cstdio>

using namespace astro::watchdog;

static int failed = 0;
static void check(bool good, const char *what) {
    std::printf("%s %s\n", good ? "ok  " : "BAD ", what);
    failed += !good;
}

int main() {
    constexpr uint64_t s = 1000000u, limit = Checkins::kLimitUs;
    check(period_ms(31u) * 4u < 31000u && period_ms(31u) > 1000u, "four meals fit into the watchdog's time");
    check(period_ms(1u) >= 1000u && period_ms(0u) == 1000u, "never without a pause");
    Checkins c;
    check(!c.late(1000u * s), "silence before the first word is no fault");
    c.checkin(10u * s);
    check(!c.late(10u * s + limit) && c.late(11u * s + limit), "late after the limit, not before");
    check(!c.late(5u * s), "a clock that seems to go back is no fault");
    c.checkin(400u * s);
    check(!c.late(401u * s), "a word makes it good again");
    c.disable();
    check(!c.late(4000u * s), "switched off: no fault");
    c.enable(4000u * s);
    check(!c.late(4001u * s) && c.late(4001u * s + limit), "switched on: the time begins again");
    c.gone();
    check(!c.late(9000u * s), "watchdogd has gone: launchd's business");
    std::puts(failed ? "FAILED" : "ALL OK");
    return failed != 0;
}
