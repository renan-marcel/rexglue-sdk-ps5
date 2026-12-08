/**
 * @file        gpu/xenos/custom_texture/mipgen.cpp
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "gpu/xenos/custom_texture/mipgen.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace rex::gpu::custom_texture {

namespace {

float SrgbToLinear(float value) {
  return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
}

float LinearToSrgb(float value) {
  return value <= 0.0031308f ? value * 12.92f : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
}

/** Averages a 2x2 footprint (1x2 or 2x1 at odd edges) in float, filter aware. */
template <typename Load>
std::array<float, 4> Average(u32 width, u32 height, u32 x, u32 y, MipFilter filter, Load load) {
  u32 x1 = std::min(x * 2 + 1, width - 1), y1 = std::min(y * 2 + 1, height - 1);
  const std::array<std::array<u32, 2>, 4> taps = {
      {{x * 2, y * 2}, {x1, y * 2}, {x * 2, y1}, {x1, y1}}};
  std::array<float, 4> sum{};
  for (const auto& tap : taps) {
    std::array<float, 4> texel = load(tap[0], tap[1]);
    for (size_t c = 0; c < 4; ++c) {
      sum[c] += texel[c];
    }
  }
  for (float& value : sum) {
    value *= 0.25f;
  }
  if (filter == MipFilter::kNormal) {
    float length = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
    if (length > 1e-6f) {
      for (size_t c = 0; c < 3; ++c) {
        sum[c] /= length;
      }
    }
  }
  return sum;
}

}  // namespace

std::optional<MipFilter> ParseMipFilter(std::string_view name) {
  if (name == "color")
    return MipFilter::kColor;
  if (name == "linear")
    return MipFilter::kLinear;
  if (name == "normal")
    return MipFilter::kNormal;
  return std::nullopt;
}

const char* GetMipFilterName(MipFilter filter) {
  switch (filter) {
    case MipFilter::kColor:
      return "color";
    case MipFilter::kLinear:
      return "linear";
    case MipFilter::kNormal:
      return "normal";
  }
  return "unknown";
}

std::vector<MipLevel<u8>> GenerateMips(u32 width, u32 height, std::span<const u8> rgba,
                                       u32 level_count, MipFilter filter) {
  std::vector<MipLevel<u8>> levels;
  levels.push_back({width, height, std::vector<u8>(rgba.begin(), rgba.end())});
  // Two component normal maps (blue all zero) get Z reconstructed for the averaging.
  bool reconstruct_z = filter == MipFilter::kNormal &&
                       std::all_of(rgba.begin(), rgba.end(), [i = size_t(0)](u8 v) mutable {
                         return (i++ % 4) != 2 || v == 0;
                       });
  for (u32 level = 1; level < level_count; ++level) {
    const MipLevel<u8>& source = levels.back();
    if (source.width == 1 && source.height == 1) {
      break;
    }
    MipLevel<u8> next{std::max(source.width / 2, 1u), std::max(source.height / 2, 1u), {}};
    next.rgba.resize(static_cast<size_t>(next.width) * next.height * 4);
    auto load = [&](u32 x, u32 y) {
      const u8* t = source.rgba.data() + (static_cast<size_t>(y) * source.width + x) * 4;
      std::array<float, 4> v = {t[0] / 255.0f, t[1] / 255.0f, t[2] / 255.0f, t[3] / 255.0f};
      if (filter == MipFilter::kColor) {
        for (size_t c = 0; c < 3; ++c) {
          v[c] = SrgbToLinear(v[c]);
        }
      } else if (filter == MipFilter::kNormal) {
        v[0] = v[0] * 2.0f - 1.0f;
        v[1] = v[1] * 2.0f - 1.0f;
        v[2] = reconstruct_z ? std::sqrt(std::max(0.0f, 1.0f - v[0] * v[0] - v[1] * v[1]))
                             : v[2] * 2.0f - 1.0f;
      }
      return v;
    };
    for (u32 y = 0; y < next.height; ++y) {
      for (u32 x = 0; x < next.width; ++x) {
        std::array<float, 4> v = Average(source.width, source.height, x, y, filter, load);
        if (filter == MipFilter::kColor) {
          for (size_t c = 0; c < 3; ++c) {
            v[c] = LinearToSrgb(v[c]);
          }
        } else if (filter == MipFilter::kNormal) {
          for (size_t c = 0; c < 3; ++c) {
            v[c] = v[c] * 0.5f + 0.5f;
          }
          if (reconstruct_z) {
            v[2] = 0.0f;
          }
        }
        u8* out = next.rgba.data() + (static_cast<size_t>(y) * next.width + x) * 4;
        for (size_t c = 0; c < 4; ++c) {
          out[c] = static_cast<u8>(std::clamp(std::lround(v[c] * 255.0f), 0l, 255l));
        }
      }
    }
    levels.push_back(std::move(next));
  }
  return levels;
}

std::vector<MipLevel<float>> GenerateMips(u32 width, u32 height, std::span<const float> rgba,
                                          u32 level_count, MipFilter filter) {
  std::vector<MipLevel<float>> levels;
  levels.push_back({width, height, std::vector<float>(rgba.begin(), rgba.end())});
  MipFilter float_filter = filter == MipFilter::kNormal ? MipFilter::kNormal : MipFilter::kLinear;
  for (u32 level = 1; level < level_count; ++level) {
    const MipLevel<float>& source = levels.back();
    if (source.width == 1 && source.height == 1) {
      break;
    }
    MipLevel<float> next{std::max(source.width / 2, 1u), std::max(source.height / 2, 1u), {}};
    next.rgba.resize(static_cast<size_t>(next.width) * next.height * 4);
    auto load = [&](u32 x, u32 y) {
      const float* t = source.rgba.data() + (static_cast<size_t>(y) * source.width + x) * 4;
      return std::array<float, 4>{t[0], t[1], t[2], t[3]};
    };
    for (u32 y = 0; y < next.height; ++y) {
      for (u32 x = 0; x < next.width; ++x) {
        std::array<float, 4> v = Average(source.width, source.height, x, y, float_filter, load);
        std::copy(v.begin(), v.end(),
                  next.rgba.begin() + static_cast<std::ptrdiff_t>((y * next.width + x) * 4));
      }
    }
    levels.push_back(std::move(next));
  }
  return levels;
}

}  // namespace rex::gpu::custom_texture
