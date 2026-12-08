/**
 * @file        gpu/xenos/custom_texture/texture_id.cpp
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "gpu/xenos/custom_texture/texture_id.h"

#include <array>
#include <format>

#include <xxhash.h>

namespace rex::gpu::custom_texture {

u64 ComputeTextureId(const GuestTextureDesc& desc, std::span<const u8> guest_base_data) {
  // Explicit little endian words, so the id does not depend on struct layout or host endianness.
  const std::array<u32, 11> words = {
      kTextureIdVersion,
      desc.format,
      desc.dimension,
      desc.width,
      desc.height,
      desc.depth_or_array_size,
      desc.pitch,
      desc.mip_max_level,
      desc.endianness,
      static_cast<u32>(desc.tiled),
      static_cast<u32>(desc.packed_mips),
  };
  std::array<u8, words.size() * 4> header;
  for (size_t i = 0; i < words.size(); ++i) {
    for (size_t b = 0; b < 4; ++b) {
      header[i * 4 + b] = static_cast<u8>(words[i] >> (8 * b));
    }
  }
  XXH3_state_t* state = XXH3_createState();
  XXH3_64bits_reset(state);
  XXH3_64bits_update(state, header.data(), header.size());
  if (!guest_base_data.empty()) {
    XXH3_64bits_update(state, guest_base_data.data(), guest_base_data.size());
  }
  u64 id = XXH3_64bits_digest(state);
  XXH3_freeState(state);
  return id;
}

std::string FormatTextureId(u64 id) {
  return std::format("{:016x}", id);
}

std::optional<u64> ParseTextureId(std::string_view text) {
  if (text.size() != 16) {
    return std::nullopt;
  }
  u64 id = 0;
  for (char c : text) {
    u32 digit;
    if (c >= '0' && c <= '9') {
      digit = static_cast<u32>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      digit = static_cast<u32>(c - 'a' + 10);
    } else if (c >= 'A' && c <= 'F') {
      digit = static_cast<u32>(c - 'A' + 10);
    } else {
      return std::nullopt;
    }
    id = (id << 4) | digit;
  }
  return id;
}

const char* GetDimensionName(u32 dimension) {
  switch (dimension) {
    case 0:
      return "1d";
    case 1:
      return "2d";
    case 2:
      return "3d";
    case 3:
      return "cube";
    default:
      return "invalid";
  }
}

std::optional<u32> ParseDimensionName(std::string_view name) {
  for (u32 i = 0; i < 4; ++i) {
    if (name == GetDimensionName(i)) {
      return i;
    }
  }
  return std::nullopt;
}

}  // namespace rex::gpu::custom_texture
