// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

namespace astro {

/* What macOS wants to know about an input device. The strings and the descriptor have to stay */
struct HidKind {
    const char *name, *product;
    uint32_t vendor, id, usage; /* of the page Generic Desktop: 2 is a mouse, 6 a keyboard */
    const uint8_t *descriptor;
    uint32_t descriptor_bytes, report_bytes;
};

class Hid {
    HidKind kind_{};
    void *device_{}, *report_{};
    uint8_t *bytes_{};

  public:
    bool publish(const HidKind &kind) noexcept;
    void send(const uint8_t *report) noexcept; /* kind.report_bytes */
};

} // namespace astro
