// SPDX-License-Identifier: MIT
#pragma once
#include "gpu_hw.hpp"
#include "rk3588_graphics_kpi.hpp"

namespace malum::rk3588_mali {
astro::gpu::More grow_tiler_heap(uintptr_t owner, uint64_t va) noexcept;

/* Memory for the GPU from whatever pages there are, empty and written back. Without a lock: it may have to wait for memory */
IOBufferMemoryDescriptor *make_pages(uint32_t bytes) noexcept;
void release_pages(IOBufferMemoryDescriptor *) noexcept;
}
