/**
 * @file        gpu/xenos/custom_texture/dumper.h
 * @brief       Writes the guest textures the title loads to a dump folder
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <expected>
#include <filesystem>
#include <mutex>
#include <span>
#include <string>
#include <unordered_set>

#include <rex/types.h>

#include "gpu/xenos/custom_texture/dds.h"
#include "gpu/xenos/custom_texture/manifest.h"
#include "gpu/xenos/custom_texture/texture_id.h"

namespace rex::gpu::custom_texture {

/**
 * Untiles and byte swaps the base level of a guest texture, every layer, into a DDS image in the
 * dump format of the guest format. Refuses 3D textures and formats without a dump format.
 *
 * @param guest_base_data Guest memory from the base address, at least the base level extent.
 */
std::expected<DdsImage, std::string> ExtractGuestBaseLevel(const GuestTextureDesc& desc,
                                                           std::span<const u8> guest_base_data);

enum class DumpStatus : u8 {
  kDumped,
  kDuplicate,         /**< Already dumped, in this session or a previous one. */
  kUnsupportedFormat, /**< No lossless dump format for the guest format. */
  kUnsupportedDimension,
  kLimitReached,
  kInvalidData,
  kIoError,
};

const char* GetDumpStatusName(DumpStatus status);

struct DumpResult {
  DumpStatus status;
  std::string message;
  u64 bytes_written = 0;
};

/**
 * Dumps textures once each into a folder: <id>.dds, an optional <id>.png preview, and the
 * <id>.toml manifest written last. Arrays and cubes keep their layers in the DDS and stack them
 * from top to bottom in the preview. Thread safe.
 */
class TextureDumper {
 public:
  struct Options {
    std::filesystem::path directory;
    bool write_preview = true;
    u32 max_count = 0; /**< 0 for no limit. */
  };

  explicit TextureDumper(Options options) : options_(std::move(options)) {}

  /**
   * Creates the folder, removes interrupted temporary files and records the complete dumps
   * already there, so they are not written again.
   *
   * @return The count of complete dumps found, or an error when the folder cannot be created.
   */
  std::expected<u32, std::string> Initialize();

  DumpResult Dump(const GuestTextureDesc& desc, std::span<const u8> guest_base_data, u64 id);

  bool IsDumped(u64 id) const;
  const Options& options() const { return options_; }

  /**
   * Checks that a dump is complete: the manifest parses, names this id, and the DDS file exists
   * with the recorded size and hash.
   */
  static std::expected<DumpManifest, std::string> ValidateDump(
      const std::filesystem::path& directory, u64 id, bool check_hash = true);

 private:
  Options options_;
  mutable std::mutex mutex_;
  std::unordered_set<u64> dumped_;
  std::unordered_set<u64> refused_;
  u32 dumped_this_session_ = 0;
};

}  // namespace rex::gpu::custom_texture
