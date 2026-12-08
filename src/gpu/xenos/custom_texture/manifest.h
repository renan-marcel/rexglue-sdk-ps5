/**
 * @file        gpu/xenos/custom_texture/manifest.h
 * @brief       TOML manifests of texture dumps and replacement packs
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include <rex/types.h>

#include "gpu/xenos/custom_texture/formats.h"
#include "gpu/xenos/custom_texture/texture_id.h"

namespace rex::gpu::custom_texture {

inline constexpr u32 kDumpManifestVersion = 1;
inline constexpr u32 kPackManifestVersion = 1;
inline constexpr std::string_view kPackManifestName = "pack.toml";

/**
 * Sidecar manifest of one dumped texture, <id>.toml next to <id>.dds. It is written last, so a
 * dump without a manifest, or whose image does not match data_size and data_hash, is incomplete.
 */
struct DumpManifest {
  u64 id = 0;
  GuestTextureDesc guest;
  Format format = Format::kUnknown; /**< Format of the DDS image. */
  std::string file;                 /**< DDS file name, relative to the manifest. */
  std::string preview;              /**< Optional PNG preview file name. */
  u32 width = 0;
  u32 height = 0;
  u32 array_size = 1; /**< 6 for cubes. */
  u32 mip_levels = 1; /**< Levels in the DDS file, the base only. */
  bool cube = false;
  u64 data_size = 0;     /**< Bytes of the DDS file. */
  std::string data_hash; /**< XXH3 64 of the DDS file. */
};

std::string SerializeDumpManifest(const DumpManifest& manifest);
std::expected<DumpManifest, std::string> ParseDumpManifest(std::string_view text);

/** One replacement in a pack. */
struct PackEntry {
  u64 id = 0;
  std::string file; /**< DDS file, relative to the pack folder. */
  Format format = Format::kUnknown;
  u32 width = 0;
  u32 height = 0;
  u32 mip_levels = 1;
  u32 array_size = 1;
  bool cube = false;
  u64 data_size = 0;     /**< Bytes of the DDS file. */
  std::string data_hash; /**< XXH3 64 of the DDS file. */
  std::string source_file;
  std::string source_format; /**< Format of the source image, such as PNG RGBA8 or BC7. */
  // The guest texture, checked against the texture the id matched.
  u32 guest_format = 0;
  u32 guest_dimension = 1;
  u32 guest_width = 0;
  u32 guest_height = 0;
  u32 guest_array_size = 1;
};

struct PackManifest {
  u32 version = kPackManifestVersion;
  std::string name;
  std::vector<PackEntry> entries;
};

std::string SerializePackManifest(const PackManifest& manifest);
/** Parses a pack manifest. Entries with errors are skipped and described in entry_errors. */
std::expected<PackManifest, std::string> ParsePackManifest(
    std::string_view text, std::vector<std::string>* entry_errors = nullptr);

}  // namespace rex::gpu::custom_texture
