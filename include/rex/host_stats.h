/**
 * @file        rex/host_stats.h
 * @brief       Process-wide totals for performance indicators
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

// Writers add to these on their own threads. Readers sample them and compute rates from the
// difference between two samples.

#include <atomic>
#include <cstdint>

namespace rex::host_stats {

/** Frames the guest presented (VdSwap calls). */
inline std::atomic<uint64_t> guest_swaps{0};

/** GPU time spent executing the guest's command buffers, from Vulkan timestamps. */
inline std::atomic<uint64_t> gpu_busy_ns{0};

/** Whether gpu_busy_ns is being measured, which needs timestamps on the device. */
inline std::atomic<bool> gpu_timing_available{false};

}  // namespace rex::host_stats
