#pragma once
// Process-wide totals for performance indicators. Writers add to them on their own threads;
// readers sample them and compute rates from the difference between two samples.

#include <atomic>
#include <cstdint>

namespace rex::host_stats {

// Frames the guest presented (VdSwap calls).
inline std::atomic<uint64_t> guest_swaps{0};
// GPU time spent executing the guest's command buffers, from Vulkan timestamps.
inline std::atomic<uint64_t> gpu_busy_ns{0};
// Whether gpu_busy_ns is being measured (the device can write timestamps).
inline std::atomic<bool> gpu_timing_available{false};

}  // namespace rex::host_stats
