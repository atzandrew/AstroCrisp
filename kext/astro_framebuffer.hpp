// SPDX-License-Identifier: MIT
/* Between macOS's display service (astro_framebuffer.cpp, astro_frames.cpp) and those who draw its pictures (astro_display.cpp) */
#pragma once
#include "../boot/picture.h"
#include "astro_panel.hpp"
#include "swaps.hpp"
#include "vma2_kpi.hpp"

namespace astro::display {

/* The panel's identity for macOS; made up. The touchscreen belongs to it (astro_touch.cpp) */
inline constexpr char kPanelUuid[] = "8F5376FD-951C-40C0-A937-55A246B2D28B";
inline constexpr uint32_t kWidth = DESKTOP_W, kHeight = DESKTOP_H; /* as macOS sees the panel */

bool register_iomfb(malum::IOService *provider) noexcept;
/* The surface that the GPU draws while its swap has returned already, in case the CPU has to copy it */
void keep(malum::IOSurface *surface) noexcept;
void copy_kept(uint64_t turn) noexcept;

malum::IOReturn offer(uint32_t surface, uint64_t &turn, const panel::Swap &swap) noexcept;
malum::IOReturn present(const Frame &frame, const panel::Swap &swap) noexcept;
/* Where the pointer is on a desktop of `space_width` by `space_height`, or nowhere without pixels. The swap, if there is nothing else in it */
void present_pointer(const Layer &image, const Rect &to, uint32_t space_width, uint32_t space_height, const panel::Swap &swap) noexcept;
void show_console() noexcept;

bool init_notifications() noexcept;
void note_frame(void *client, uint32_t id, uint64_t requested, uint64_t ticks) noexcept;
void notify_forget(void *client) noexcept;
malum::IOReturn register_port(void *client, void *port, uint32_t type, bool closed) noexcept;
malum::IOReturn frame_method(void *client, malum::task_t task, uint32_t selector, malum::IOExternalMethodArguments *args) noexcept;

} // namespace astro::display
