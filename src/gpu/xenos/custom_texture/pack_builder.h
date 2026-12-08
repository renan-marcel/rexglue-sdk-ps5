/**
 * @file        gpu/xenos/custom_texture/pack_builder.h
 * @brief       Offline conversion of edited or upscaled dumps into a replacement pack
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
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <rex/types.h>

#include "gpu/xenos/custom_texture/dds.h"
#include "gpu/xenos/custom_texture/manifest.h"
#include "gpu/xenos/custom_texture/mipgen.h"

namespace rex::gpu::custom_texture {

enum class MipMode : u8 {
  kGenerate, /**< Full chain from the base level, uncompressed sources only. */
  kKeep,     /**< The levels of a DDS source, or one level for other images. */
  kNone,     /**< The base level only. */
};

std::optional<MipMode> ParseMipMode(std::string_view name);
const char* GetMipModeName(MipMode mode);

struct BuildSettings {
  /** Pack format, nullopt for automatic: the format of a BC encoded source, else by guest. */
  std::optional<Format> format;
  MipMode mips = MipMode::kGenerate;
  MipFilter mip_filter = MipFilter::kColor;
};

/** Settings for every texture, and rules that override them, the first match winning. */
struct BuildProfile {
  struct Rule {
    std::optional<u64> id;
    std::optional<u32> guest_format;
    std::optional<Format> format;
    bool format_auto = false;
    std::optional<MipMode> mips;
    std::optional<MipFilter> mip_filter;
  };
  BuildSettings defaults;
  std::vector<Rule> rules;
};

/**
 * Parses a profile: a [default] table and [[rule]] tables, each with optional format ("auto" or
 * BC1 to BC7), mips (generate, keep, none) and mip_filter (color, linear, normal), rules matching
 * by id and or guest_format.
 */
std::expected<BuildProfile, std::string> ParseBuildProfile(std::string_view text);

BuildSettings ResolveBuildSettings(const BuildProfile& profile, const DumpManifest& dump);

/** Automatic format for a guest format when the source is not BC encoded. */
Format ChooseDefaultFormat(u32 guest_format);

/** A decoded source image, or a DDS one that may already be BC encoded. */
struct SourceImage {
  u32 width = 0;
  u32 height = 0;   /**< Every layer stacked vertically for arrays and cubes. */
  u32 channels = 4; /**< Components the file stores. */
  bool hdr = false; /**< rgba_float holds the data instead of rgba8. */
  std::vector<u8> rgba8;
  std::vector<float> rgba_float;
  std::optional<DdsImage> dds; /**< Set for DDS sources, layers and levels kept. */
  std::string description;     /**< Format of the source, for the pack manifest. */
};

/** Loads PNG, TGA, JPEG, BMP, HDR or DDS. */
std::expected<SourceImage, std::string> LoadSourceImage(const std::filesystem::path& path);

/**
 * Converts a source into a pack image for a dumped texture after validating its size, layers,
 * channels, format and levels against the dump.
 *
 * @param original The dumped image, to check which components the original uses, or null.
 */
std::expected<DdsImage, std::string> BuildReplacementImage(const DumpManifest& dump,
                                                           const DdsImage* original,
                                                           const SourceImage& source,
                                                           const BuildSettings& settings);

struct BuildOptions {
  std::filesystem::path dump_directory;
  std::filesystem::path input_directory; /**< Edited images named <id>.<ext>. */
  std::filesystem::path output_directory;
  std::string name;
  BuildProfile profile;
  bool verify_dump_hashes = true;
};

struct BuildItem {
  u64 id = 0;
  std::string file; /**< The file the message is about. */
  enum class Result : u8 { kBuilt, kNoSource, kFailed } result = Result::kFailed;
  std::string message;
};

struct BuildReport {
  std::vector<BuildItem> items;
  u32 built = 0;
  u32 no_source = 0;
  u32 failed = 0;
  PackManifest manifest;
};

/**
 * Builds a pack from every complete dump with an edited source. A texture that fails is
 * reported and left out without stopping the others. Errors only for what stops the whole
 * build: unreadable folders or an unwritable manifest.
 */
std::expected<BuildReport, std::string> BuildPack(const BuildOptions& options);

struct PackCheck {
  u64 id;
  std::string file;
  std::string error; /**< Empty when the entry is valid. */
};

/** Reads every entry's file of a pack and checks it against the manifest. */
std::expected<std::vector<PackCheck>, std::string> VerifyPack(
    const std::filesystem::path& directory, std::vector<std::string>* warnings);

}  // namespace rex::gpu::custom_texture
