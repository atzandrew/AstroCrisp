// SPDX-License-Identifier: MIT
#pragma once
#include "g610_gpu.hpp"
#include "vma2_kpi.hpp"

namespace astro {
bool start_gpu() noexcept;
/* Takes the GPU's power away until the next job, if may() says so when no job can come in between. True if it is off */
bool rest_gpu(bool (*may)()) noexcept;
uint32_t gpu_wakes() noexcept; /* how often it has come back from that */
bool offer_gpu(const malum::MmioRegion &regs, const malum::g610::Features &features) noexcept;
}
