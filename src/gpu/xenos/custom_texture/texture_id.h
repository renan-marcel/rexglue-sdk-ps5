/**
 * @file        gpu/xenos/custom_texture/texture_id.h
 * @brief       Stable identifiers of guest textures for dumps and replacement packs
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <rex/types.h>

namespace rex::gpu::custom_texture {

/** Bumped when the identifier inputs change, so old dumps and packs stop matching. */
inline constexpr u32 kTextureIdVersion = 1;

/** Guest texture metadata that, with the guest data, identifies a texture. */
struct GuestTextureDesc {
  u32 format = 0;    /**< xenos::TextureFormat value. */
  u32 dimension = 1; /**< xenos::DataDimension value. */
  u32 width = 0;
  u32 height = 0;
  u32 depth_or_array_size = 1; /**< 6 for cubes. */
  u32 pitch = 0;               /**< Base row pitch in texels divided by 32, as in the key. */
  u32 mip_max_level = 0;
  u32 endianness = 0; /**< xenos::Endian value. */
  bool tiled = false;
  bool packed_mips = false;

  bool operator==(const GuestTextureDesc&) const = default;
};

/**
 * Hashes the metadata and the guest base level bytes, as stored in guest memory, with XXH3 64.
 * The base address is left out, so the same texture loaded at another address keeps its id.
 *
 * @param guest_base_data Guest memory of the base level, every array layer, still tiled and
 * byte swapped.
 */
u64 ComputeTextureId(const GuestTextureDesc& desc, std::span<const u8> guest_base_data);

/** Formats an id as 16 lowercase hex digits, the file name stem in dumps and packs. */
std::string FormatTextureId(u64 id);

/** Parses 16 hex digits, upper or lower case, written by FormatTextureId. */
std::optional<u64> ParseTextureId(std::string_view text);

/** Name of a xenos::DataDimension value: 1d, 2d, 3d or cube. */
const char* GetDimensionName(u32 dimension);
std::optional<u32> ParseDimensionName(std::string_view name);

}  // namespace rex::gpu::custom_texture
