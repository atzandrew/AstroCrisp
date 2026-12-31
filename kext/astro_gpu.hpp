// SPDX-License-Identifier: MIT
#pragma once
#include "g610_gpu.hpp"
#include "vma2_kpi.hpp"

namespace astro {
bool start_gpu() noexcept;
bool offer_gpu(const malum::MmioRegion &regs, const malum::g610::Features &features) noexcept;
}
