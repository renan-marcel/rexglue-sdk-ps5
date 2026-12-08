/**
 * @file        graphics/custom_texture/manager.h
 * @brief       Runtime side of custom textures: dumping, pack lookup, budgets and statistics
 *
 * Backend independent. A texture cache calls it when it loads the base level of a guest texture
 * and uploads the image it returns, or keeps the guest texture when it returns an error.
 *
 * @copyright   Copyright (c) 2026 Recapix
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <atomic>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>

#include <rex/types.h>

#include "graphics/custom_texture/dumper.h"
#include "graphics/custom_texture/pack.h"

namespace rex::graphics::custom_texture {

struct ManagerConfig {
  bool dump_enabled = false;
  std::filesystem::path dump_directory;
  bool dump_preview = true;
  u32 dump_max_count = 0;

  bool replace_enabled = false;
  std::filesystem::path pack_directory;
  u32 max_dimension = 4096;
  u64 memory_budget_bytes = 512ull << 20;

  bool diagnostics = false; /**< Logs every event and periodic statistics. */
};

/** Counters since start up. */
struct Stats {
  u64 textures_identified = 0;
  u64 dumped = 0;
  u64 dump_duplicates = 0;
  u64 dump_unsupported = 0; /**< Formats or dimensions without a dump path. */
  u64 dump_failures = 0;
  u64 replacements_applied = 0;
  u64 replacements_released = 0;
  u64 validation_failures = 0;
  u64 unsupported_formats = 0; /**< Entries whose format the device cannot sample. */
  u64 fallbacks = 0;           /**< Pack entries matched but the guest texture was kept. */
  u64 memory_used_bytes = 0;
  u64 memory_peak_bytes = 0;

  // Render thread cost, measured by the backport for PS5.
  u64 identify_time_ns_total = 0; /**< Hashing the guest base levels. */
  u64 identify_time_ns_max = 0;
  u64 dump_time_ns_total = 0; /**< Untiling, encoding and writing dumps, duplicates included. */
  u64 dump_time_ns_max = 0;
  u64 image_loads = 0;              /**< Replacement DDS files read and checked. */
  u64 image_load_time_ns_total = 0; /**< Reading and checking replacement DDS files. */
  u64 image_load_time_ns_max = 0;
};

class CustomTextureManager {
 public:
  explicit CustomTextureManager(ManagerConfig config);
  ~CustomTextureManager();

  /** Prepares the dump folder and loads the pack, logging any problem. Features that fail stay off.
   */
  void Initialize();

  bool IsActive() const { return IsDumpActive() || IsReplaceActive(); }
  bool IsDumpActive() const { return dumper_ != nullptr; }
  bool IsReplaceActive() const { return pack_ != nullptr; }
  const ManagerConfig& config() const { return config_; }
  /** The diagnostics setting applies without a restart. Call on the render thread. */
  void SetDiagnostics(bool diagnostics) { config_.diagnostics = diagnostics; }

  /** Formats and limits of the device, the setting limit applies on top of max_dimension. */
  void SetDeviceCapabilities(const FormatSupport& support, u32 max_dimension, u32 max_layers);
  const FormatSupport& format_support() const { return format_support_; }

  u64 Identify(const GuestTextureDesc& desc, std::span<const u8> guest_base_data);
  void Dump(const GuestTextureDesc& desc, std::span<const u8> guest_base_data, u64 id);

  /** True when the pack has an entry for the id. */
  bool HasReplacement(u64 id) const;

  /**
   * Validates the entry for the id and loads its image, reserving its memory in the budget.
   * kNotInPack when the pack has no entry. Every other error counts as a fallback to the guest
   * texture and is logged. On success the caller must later call ReleaseReplacement with the
   * returned image size, or ReportUploadFailure when it cannot use the image.
   */
  std::expected<DdsImage, ReplacementError> AcquireReplacement(const GuestTextureDesc& desc,
                                                               u64 id);
  void ReportUploadFailure(u64 id, u64 reserved_bytes, const std::string& reason);
  void ReportApplied(u64 id);
  void ReleaseReplacement(u64 reserved_bytes);

  Stats GetStats() const;
  void LogStats() const;
  /** Logs statistics at most every interval when diagnostics are on and something changed. */
  void LogStatsPeriodically(u64 now_ms);

 private:
  void LogFallback(u64 id, const ReplacementError& error);

  ManagerConfig config_;
  std::unique_ptr<TextureDumper> dumper_;
  std::unique_ptr<ReplacementPack> pack_;
  FormatSupport format_support_;
  ReplacementLimits limits_;

  std::atomic<u64> textures_identified_{0};
  std::atomic<u64> dumped_{0};
  std::atomic<u64> dump_duplicates_{0};
  std::atomic<u64> dump_unsupported_{0};
  std::atomic<u64> dump_failures_{0};
  std::atomic<u64> replacements_applied_{0};
  std::atomic<u64> replacements_released_{0};
  std::atomic<u64> validation_failures_{0};
  std::atomic<u64> unsupported_formats_{0};
  std::atomic<u64> fallbacks_{0};
  std::atomic<u64> memory_used_bytes_{0};
  std::atomic<u64> memory_peak_bytes_{0};
  std::atomic<u64> identify_time_ns_total_{0};
  std::atomic<u64> identify_time_ns_max_{0};
  std::atomic<u64> dump_time_ns_total_{0};
  std::atomic<u64> dump_time_ns_max_{0};
  std::atomic<u64> image_loads_{0};
  std::atomic<u64> image_load_time_ns_total_{0};
  std::atomic<u64> image_load_time_ns_max_{0};

  mutable std::mutex log_mutex_;
  std::unordered_set<u64> logged_failures_; /**< Ids whose fallback was logged once. */
  u64 last_stats_log_ms_ = 0;
  u64 last_stats_signature_ = 0;
};

}  // namespace rex::graphics::custom_texture
