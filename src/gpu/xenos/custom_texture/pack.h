/**
 * @file        gpu/xenos/custom_texture/pack.h
 * @brief       Replacement packs: lookup by texture id and validation before use
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <expected>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/types.h>

#include "gpu/xenos/custom_texture/dds.h"
#include "gpu/xenos/custom_texture/manifest.h"

namespace rex::gpu::custom_texture {

enum class ReplacementStatus : u8 {
  kApplied,
  kNotInPack,
  kGuestMismatch,      /**< The entry describes another guest texture. */
  kUnsupportedTexture, /**< 3D or another texture kind packs cannot replace. */
  kIncompatibleFormat, /**< The format cannot stand in for the guest format. */
  kUnsupportedFormat,  /**< The device cannot sample the format. */
  kTooLarge,
  kMemoryLimit,
  kInvalidEntry,
  kCorruptData, /**< The file is missing, or does not match the manifest. */
  kAllocationFailed,
};

const char* GetReplacementStatusName(ReplacementStatus status);

struct ReplacementError {
  ReplacementStatus status;
  std::string reason;
};

/** Pack formats the device can sample with linear filtering and upload to, from the backend. */
struct FormatSupport {
  std::array<bool, 12> supported{};

  bool IsSupported(Format format) const {
    auto index = static_cast<size_t>(format);
    return index < supported.size() && supported[index];
  }
  void Set(Format format, bool value) {
    auto index = static_cast<size_t>(format);
    if (index < supported.size()) {
      supported[index] = value;
    }
  }
};

struct ReplacementLimits {
  u32 max_dimension = 4096;   /**< Width and height, the smaller of the setting and device. */
  u32 max_array_layers = 256; /**< From the device. */
  u64 memory_budget_bytes = 512ull << 20;
};

/**
 * Checks an entry against the guest texture its id matched, the device and the limits. Does no
 * I/O.
 *
 * @param memory_used_bytes Bytes the replacements in use occupy.
 */
std::expected<void, ReplacementError> ValidateEntry(const PackEntry& entry,
                                                    const GuestTextureDesc& guest,
                                                    const FormatSupport& support,
                                                    const ReplacementLimits& limits,
                                                    u64 memory_used_bytes);

/** Bytes of the GPU image an entry needs, without alignment. */
u64 GetEntryImageSize(const PackEntry& entry);

class ReplacementPack {
 public:
  /**
   * Reads pack.toml from a folder. Invalid entries are skipped and described in warnings, as are
   * duplicate ids, for which the first entry stays.
   */
  static std::expected<ReplacementPack, std::string> Load(const std::filesystem::path& directory,
                                                          std::vector<std::string>* warnings);

  const PackEntry* Find(u64 id) const;
  const std::unordered_map<u64, PackEntry>& entries() const { return entries_; }
  size_t size() const { return entries_.size(); }
  const std::filesystem::path& directory() const { return directory_; }
  const std::string& name() const { return name_; }

  /** Reads an entry's DDS file and checks it against the manifest. */
  std::expected<DdsImage, ReplacementError> LoadImage(const PackEntry& entry) const;

 private:
  std::filesystem::path directory_;
  std::string name_;
  std::unordered_map<u64, PackEntry> entries_;
};

}  // namespace rex::gpu::custom_texture
