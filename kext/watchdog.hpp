// SPDX-License-Identifier: MIT
#pragma once
/* The rules of the watchdog: what watchdogd may ask, and when it has been silent for too long. No macOS in here, so watchdog_test.cpp can run it.
 *
 * What watchdogd does is from its own program in macOS 26B131: it looks for a service of the class IOWatchdog, opens it with type 1, and calls the
 * numbers below. Without the service it only goes on in a virtual machine. */
#include <stdint.h>

namespace astro::watchdog {

enum Call : uint32_t {
    kCheckEnabled = 0u,        /* out: 1 number, is watchdogd to watch macOS's services */
    kCheckin = 1u,             /* watchdogd is well */
    kPanic = 2u,               /* in: kPanicBytes of text. A service does not answer, and macOS should panic */
    kDisable = 3u,             /* watchdogd stops watching, and its silence means nothing */
    kEnable = 4u,
    kCheckDefanged = 5u,       /* out: 1 number, is it only to say what it sees */
    kCheckIoKitMonitoring = 9u /* out: 2 bytes, does the driver watch whether IOKit stays busy. This one does not */
    /* 6, 7 and 8 are Apple's tests: a hang of the core, of the watchdog and of IOKit */
};
constexpr uint32_t kOpenType = 1u, kPanicBytes = 0x800u;

/* A third of the watchdog's time would do. This leaves room for a thread that comes late. */
constexpr uint32_t period_ms(uint32_t seconds) noexcept {
    return seconds >= 6u ? seconds * 1000u / 6u : 1000u;
}

/* The silence of watchdogd. Nothing is late before its first word, while it has switched itself off, or when it has gone: launchd starts it again. */
struct Checkins {
    static constexpr uint64_t kLimitUs = 240000000u; /* our number: watchdogd speaks every few seconds, also when the start keeps all cores busy */
    uint64_t last = 0u;
    bool on = true, heard = false;

    void checkin(uint64_t now) noexcept { last = now, heard = true; }
    void enable(uint64_t now) noexcept { on = true, last = now; }
    void disable() noexcept { on = false; }
    void gone() noexcept { on = true, heard = false; }
    bool late(uint64_t now) const noexcept { return on && heard && now > last && now - last > kLimitUs; }
};

} // namespace astro::watchdog
