/**
 * @file        graphics/custom_texture/manager.cpp
 *
 * @copyright   Copyright (c) 2026 Recapix
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "graphics/custom_texture/manager.h"

#include <algorithm>
#include <chrono>

#include <rex/logging.h>

namespace rex::graphics::custom_texture {

namespace {

constexpr u64 kStatsLogIntervalMs = 10000;

u64 NowNs() {
  return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count());
}

/** Adds a duration to a total and raises the maximum. Never less than 1 ns, so a measured event
 * always shows. */
void AddTime(std::atomic<u64>& total, std::atomic<u64>& max, u64 start_ns) {
  u64 elapsed = std::max<u64>(NowNs() - start_ns, 1);
  total.fetch_add(elapsed, std::memory_order_relaxed);
  u64 current = max.load(std::memory_order_relaxed);
  while (elapsed > current &&
         !max.compare_exchange_weak(current, elapsed, std::memory_order_relaxed)) {}
}

}  // namespace

CustomTextureManager::CustomTextureManager(ManagerConfig config) : config_(std::move(config)) {
  limits_.max_dimension = config_.max_dimension;
  limits_.memory_budget_bytes = config_.memory_budget_bytes;
}

CustomTextureManager::~CustomTextureManager() {
  if (IsActive()) {
    LogStats();
  }
}

void CustomTextureManager::Initialize() {
  if (config_.dump_enabled) {
    TextureDumper::Options options;
    options.directory = config_.dump_directory;
    options.write_preview = config_.dump_preview;
    options.max_count = config_.dump_max_count;
    auto dumper = std::make_unique<TextureDumper>(std::move(options));
    if (auto existing = dumper->Initialize()) {
      REXGPU_INFO("Custom textures: dumping to {}, {} complete dumps already there",
                  config_.dump_directory.string(), *existing);
      dumper_ = std::move(dumper);
    } else {
      REXGPU_ERROR("Custom textures: dumping disabled, {}", existing.error());
    }
  }
  if (config_.replace_enabled) {
    std::vector<std::string> warnings;
    auto pack = ReplacementPack::Load(config_.pack_directory, &warnings);
    for (const std::string& warning : warnings) {
      REXGPU_WARN("Custom textures: pack entry skipped, {}", warning);
    }
    if (pack) {
      REXGPU_INFO("Custom textures: pack '{}' from {} with {} replacements", pack->name(),
                  config_.pack_directory.string(), pack->size());
      pack_ = std::make_unique<ReplacementPack>(std::move(*pack));
    } else {
      REXGPU_ERROR("Custom textures: replacements disabled, cannot load the pack: {}",
                   pack.error());
    }
  }
}

void CustomTextureManager::SetDeviceCapabilities(const FormatSupport& support, u32 max_dimension,
                                                 u32 max_layers) {
  format_support_ = support;
  limits_.max_dimension = std::min(config_.max_dimension, max_dimension);
  limits_.max_array_layers = max_layers;
  if (IsReplaceActive()) {
    std::string formats;
    for (Format format : {Format::kBC1, Format::kBC2, Format::kBC3, Format::kBC4, Format::kBC5,
                          Format::kBC6H, Format::kBC7}) {
      formats +=
          std::format(" {}={}", GetFormatName(format), support.IsSupported(format) ? "yes" : "no");
    }
    REXGPU_INFO("Custom textures: device formats{}, largest {} texels, budget {} MB", formats,
                limits_.max_dimension, limits_.memory_budget_bytes >> 20);
  }
}

u64 CustomTextureManager::Identify(const GuestTextureDesc& desc,
                                   std::span<const u8> guest_base_data) {
  textures_identified_.fetch_add(1, std::memory_order_relaxed);
  u64 start = NowNs();
  u64 id = ComputeTextureId(desc, guest_base_data);
  AddTime(identify_time_ns_total_, identify_time_ns_max_, start);
  return id;
}

void CustomTextureManager::Dump(const GuestTextureDesc& desc, std::span<const u8> guest_base_data,
                                u64 id) {
  if (!dumper_) {
    return;
  }
  u64 start = NowNs();
  DumpResult result = dumper_->Dump(desc, guest_base_data, id);
  AddTime(dump_time_ns_total_, dump_time_ns_max_, start);
  switch (result.status) {
    case DumpStatus::kDumped:
      dumped_.fetch_add(1, std::memory_order_relaxed);
      if (config_.diagnostics) {
        REXGPU_INFO("Custom textures: dumped {} ({} {}x{}x{}, {} bytes)", FormatTextureId(id),
                    GetGuestFormatName(desc.format), desc.width, desc.height,
                    desc.depth_or_array_size, result.bytes_written);
      }
      break;
    case DumpStatus::kDuplicate:
      dump_duplicates_.fetch_add(1, std::memory_order_relaxed);
      break;
    case DumpStatus::kUnsupportedFormat:
    case DumpStatus::kUnsupportedDimension:
      dump_unsupported_.fetch_add(1, std::memory_order_relaxed);
      if (config_.diagnostics) {
        REXGPU_INFO("Custom textures: not dumping {}, {}", FormatTextureId(id), result.message);
      }
      break;
    case DumpStatus::kLimitReached:
      break;
    case DumpStatus::kInvalidData:
    case DumpStatus::kIoError:
      dump_failures_.fetch_add(1, std::memory_order_relaxed);
      REXGPU_WARN("Custom textures: dumping {} failed ({}): {}", FormatTextureId(id),
                  GetDumpStatusName(result.status), result.message);
      break;
  }
}

bool CustomTextureManager::HasReplacement(u64 id) const {
  return pack_ && pack_->Find(id) != nullptr;
}

void CustomTextureManager::LogFallback(u64 id, const ReplacementError& error) {
  fallbacks_.fetch_add(1, std::memory_order_relaxed);
  std::lock_guard lock(log_mutex_);
  // A texture reloads every time the title changes its memory, log each id once.
  if (config_.diagnostics || logged_failures_.insert(id).second) {
    REXGPU_WARN("Custom textures: keeping the original texture {}, {}: {}", FormatTextureId(id),
                GetReplacementStatusName(error.status), error.reason);
  }
}

std::expected<DdsImage, ReplacementError> CustomTextureManager::AcquireReplacement(
    const GuestTextureDesc& desc, u64 id) {
  const PackEntry* entry = pack_ ? pack_->Find(id) : nullptr;
  if (!entry) {
    return std::unexpected(ReplacementError{ReplacementStatus::kNotInPack, {}});
  }
  u64 size = GetEntryImageSize(*entry);
  u64 used = memory_used_bytes_.load(std::memory_order_relaxed);
  auto valid = ValidateEntry(*entry, desc, format_support_, limits_, used);
  if (!valid) {
    if (valid.error().status == ReplacementStatus::kUnsupportedFormat) {
      unsupported_formats_.fetch_add(1, std::memory_order_relaxed);
    } else if (valid.error().status != ReplacementStatus::kMemoryLimit) {
      validation_failures_.fetch_add(1, std::memory_order_relaxed);
    }
    LogFallback(id, valid.error());
    return std::unexpected(valid.error());
  }
  u64 start = NowNs();
  auto image = pack_->LoadImage(*entry);
  image_loads_.fetch_add(1, std::memory_order_relaxed);
  AddTime(image_load_time_ns_total_, image_load_time_ns_max_, start);
  if (!image) {
    validation_failures_.fetch_add(1, std::memory_order_relaxed);
    LogFallback(id, image.error());
    return std::unexpected(image.error());
  }
  u64 now_used = memory_used_bytes_.fetch_add(size, std::memory_order_relaxed) + size;
  u64 peak = memory_peak_bytes_.load(std::memory_order_relaxed);
  while (now_used > peak &&
         !memory_peak_bytes_.compare_exchange_weak(peak, now_used, std::memory_order_relaxed)) {}
  return image;
}

void CustomTextureManager::ReportUploadFailure(u64 id, u64 reserved_bytes,
                                               const std::string& reason) {
  memory_used_bytes_.fetch_sub(reserved_bytes, std::memory_order_relaxed);
  LogFallback(id, ReplacementError{ReplacementStatus::kAllocationFailed, reason});
}

void CustomTextureManager::ReportApplied(u64 id) {
  replacements_applied_.fetch_add(1, std::memory_order_relaxed);
  if (config_.diagnostics) {
    REXGPU_INFO("Custom textures: replaced {}", FormatTextureId(id));
  }
}

void CustomTextureManager::ReleaseReplacement(u64 reserved_bytes) {
  memory_used_bytes_.fetch_sub(reserved_bytes, std::memory_order_relaxed);
  replacements_released_.fetch_add(1, std::memory_order_relaxed);
}

Stats CustomTextureManager::GetStats() const {
  Stats stats;
  stats.textures_identified = textures_identified_.load(std::memory_order_relaxed);
  stats.dumped = dumped_.load(std::memory_order_relaxed);
  stats.dump_duplicates = dump_duplicates_.load(std::memory_order_relaxed);
  stats.dump_unsupported = dump_unsupported_.load(std::memory_order_relaxed);
  stats.dump_failures = dump_failures_.load(std::memory_order_relaxed);
  stats.replacements_applied = replacements_applied_.load(std::memory_order_relaxed);
  stats.replacements_released = replacements_released_.load(std::memory_order_relaxed);
  stats.validation_failures = validation_failures_.load(std::memory_order_relaxed);
  stats.unsupported_formats = unsupported_formats_.load(std::memory_order_relaxed);
  stats.fallbacks = fallbacks_.load(std::memory_order_relaxed);
  stats.memory_used_bytes = memory_used_bytes_.load(std::memory_order_relaxed);
  stats.memory_peak_bytes = memory_peak_bytes_.load(std::memory_order_relaxed);
  stats.identify_time_ns_total = identify_time_ns_total_.load(std::memory_order_relaxed);
  stats.identify_time_ns_max = identify_time_ns_max_.load(std::memory_order_relaxed);
  stats.dump_time_ns_total = dump_time_ns_total_.load(std::memory_order_relaxed);
  stats.dump_time_ns_max = dump_time_ns_max_.load(std::memory_order_relaxed);
  stats.image_loads = image_loads_.load(std::memory_order_relaxed);
  stats.image_load_time_ns_total = image_load_time_ns_total_.load(std::memory_order_relaxed);
  stats.image_load_time_ns_max = image_load_time_ns_max_.load(std::memory_order_relaxed);
  return stats;
}

void CustomTextureManager::LogStats() const {
  Stats s = GetStats();
  REXGPU_INFO(
      "Custom textures: {} identified, {} dumped, {} duplicate, {} not dumpable, {} dump "
      "failures, {} replaced, {} released, {} invalid, {} unsupported formats, {} fallbacks, "
      "{} KB in use, {} KB peak",
      s.textures_identified, s.dumped, s.dump_duplicates, s.dump_unsupported, s.dump_failures,
      s.replacements_applied, s.replacements_released, s.validation_failures, s.unsupported_formats,
      s.fallbacks, s.memory_used_bytes >> 10, s.memory_peak_bytes >> 10);
  // Render thread cost: averages and worst single texture.
  auto ms = [](u64 ns) { return static_cast<double>(ns) / 1e6; };
  auto avg = [&](u64 total, u64 count) { return count ? ms(total) / count : 0.0; };
  REXGPU_INFO(
      "Custom textures timing: hash {:.3f} ms total, {:.3f} ms avg, {:.3f} ms max over {}; dump "
      "{:.3f} ms total, {:.3f} ms max; DDS read {:.3f} ms total, {:.3f} ms avg, {:.3f} ms max "
      "over {}",
      ms(s.identify_time_ns_total), avg(s.identify_time_ns_total, s.textures_identified),
      ms(s.identify_time_ns_max), s.textures_identified, ms(s.dump_time_ns_total),
      ms(s.dump_time_ns_max), ms(s.image_load_time_ns_total),
      avg(s.image_load_time_ns_total, s.image_loads), ms(s.image_load_time_ns_max), s.image_loads);
}

void CustomTextureManager::LogStatsPeriodically(u64 now_ms) {
  if (!config_.diagnostics || now_ms - last_stats_log_ms_ < kStatsLogIntervalMs) {
    return;
  }
  last_stats_log_ms_ = now_ms;
  Stats s = GetStats();
  u64 signature = s.textures_identified ^ (s.dumped << 8) ^ (s.replacements_applied << 16) ^
                  (s.fallbacks << 24) ^ (s.replacements_released << 32);
  if (signature != last_stats_signature_) {
    last_stats_signature_ = signature;
    LogStats();
  }
}

}  // namespace rex::graphics::custom_texture
