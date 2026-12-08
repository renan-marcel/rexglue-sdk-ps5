/**
 * @file        gpu/xenos/custom_texture/dds.h
 * @brief       DirectDraw Surface reading and writing for dumps and replacement packs
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <algorithm>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include <rex/types.h>

#include "gpu/xenos/custom_texture/formats.h"

namespace rex::gpu::custom_texture {

/**
 * A 2D texture, array or cube map. Data holds every layer one after another, each layer its levels
 * from the largest, tightly packed with no row padding, as DDS files store them.
 */
struct DdsImage {
  Format format = Format::kUnknown;
  u32 width = 0;
  u32 height = 0;
  u32 mip_count = 1;
  u32 array_size = 1; /**< 2D layers, 6 per cube. */
  bool is_cube = false;
  std::vector<u8> data;

  u64 GetExpectedDataSize() const {
    return GetSurfaceSize(format, width, height, mip_count, array_size);
  }
  /** Byte offset of a level of a layer within data. */
  u64 GetSubresourceOffset(u32 layer, u32 mip) const;
  u64 GetSubresourceSize(u32 mip) const {
    return GetLevelSize(format, std::max(width >> mip, 1u), std::max(height >> mip, 1u));
  }
};

/**
 * Parses a DDS file. Accepts the DX10 header with the formats of custom_texture::Format, legacy
 * DXT1, DXT3, DXT5, ATI1, BC4U, ATI2 and BC5U FourCCs, legacy A16B16G16R16F, and legacy 8 bit
 * luminance and 32 bit RGBA or BGRA masks, BGRA converted to RGBA. Volumes are refused.
 */
std::expected<DdsImage, std::string> ParseDds(std::span<const u8> file);

/** Serializes an image with a DX10 header, whose format names every custom_texture::Format. */
std::expected<std::vector<u8>, std::string> WriteDds(const DdsImage& image);

}  // namespace rex::gpu::custom_texture
