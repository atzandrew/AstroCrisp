// SPDX-License-Identifier: MIT
/* The panel, driven from macOS: see astro_panel.cpp */
#pragma once
#include <stdint.h>

namespace astro::panel {

/* Whom to tell when a picture has started on the panel */
struct Swap {
    void *client = nullptr;
    uint32_t id = 0u;
    uint64_t requested = 0u;
};

bool start() noexcept;

/* A picture's memory is one of PICTURES, by its number. reserve() waits for a free one; -1 after a while without. Then queue() or cancel() */
int reserve() noexcept;
void queue(int picture, const Swap &swap) noexcept;
void cancel(int picture) noexcept;
/* Waits until reserve() would not have to. False if that takes too long */
bool wait_for_room() noexcept;

/* The pointer has a layer of its own, over the picture: a part of image N of POINTERS, from byte `skip` on, somewhere on the panel. It moves without a new
 * picture. pointer_room() is an image that the panel does not use. */
struct Pointer {
    int image = -1; /* none */
    uint32_t skip = 0u, x = 0u, y = 0u, width = 0u, height = 0u;
};
void pointer(const Pointer &to, const Swap &swap) noexcept;
int pointer_room() noexcept;

void power(bool on) noexcept;
inline constexpr uint32_t kBrightest = 1023u;
void brightness(uint32_t level) noexcept;
uint32_t brightness() noexcept;
void tone(uint32_t curve) noexcept;
/* The EL2 stub shows macOS's console again */
void give_back() noexcept;

} // namespace astro::panel
