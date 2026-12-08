/**
 * @file        gpu/xenos/custom_texture/mipgen.h
 * @brief       Mip chain generation for the offline pack tool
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
#include <string_view>
#include <vector>

#include <rex/types.h>

namespace rex::gpu::custom_texture {

enum class MipFilter : u8 {
  kColor,  /**< sRGB encoded color: averaged in linear light, alpha averaged as is. */
  kLinear, /**< Linear data, masks and scalar maps: plain average of every component. */
  kNormal, /**< Tangent space normals in RGB or RG: averaged then renormalized. */
};

std::optional<MipFilter> ParseMipFilter(std::string_view name);
const char* GetMipFilterName(MipFilter filter);

/** An RGBA level, 8 bit or float. */
template <typename T>
struct MipLevel {
  u32 width;
  u32 height;
  std::vector<T> rgba;
};

/**
 * Builds level_count levels, the first a copy of the source, each next one a 2x2 box filtered
 * half size, at least 1x1.
 */
std::vector<MipLevel<u8>> GenerateMips(u32 width, u32 height, std::span<const u8> rgba,
                                       u32 level_count, MipFilter filter);
/** HDR variant: plain average, normals renormalized. */
std::vector<MipLevel<float>> GenerateMips(u32 width, u32 height, std::span<const float> rgba,
                                          u32 level_count, MipFilter filter);

}  // namespace rex::gpu::custom_texture
