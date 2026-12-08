/**
 * @file        gpu/xenos/custom_texture/formats.cpp
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "gpu/xenos/custom_texture/formats.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>

#include <rex/xenos/format.h>
#include <rex/xenos/texture.h>

namespace rex::gpu::custom_texture {

namespace {

// DXGI_FORMAT values, from dxgiformat.h.
constexpr u32 kDxgiR16G16B16A16Float = 10;
constexpr u32 kDxgiR8G8B8A8Typeless = 27;
constexpr u32 kDxgiR8G8B8A8Unorm = 28;
constexpr u32 kDxgiR8G8B8A8UnormSrgb = 29;
constexpr u32 kDxgiR8G8Unorm = 49;
constexpr u32 kDxgiR8Unorm = 61;
constexpr u32 kDxgiBC1Typeless = 70;
constexpr u32 kDxgiBC1Unorm = 71;
constexpr u32 kDxgiBC1UnormSrgb = 72;
constexpr u32 kDxgiBC2Typeless = 73;
constexpr u32 kDxgiBC2Unorm = 74;
constexpr u32 kDxgiBC2UnormSrgb = 75;
constexpr u32 kDxgiBC3Typeless = 76;
constexpr u32 kDxgiBC3Unorm = 77;
constexpr u32 kDxgiBC3UnormSrgb = 78;
constexpr u32 kDxgiBC4Typeless = 79;
constexpr u32 kDxgiBC4Unorm = 80;
constexpr u32 kDxgiBC5Typeless = 82;
constexpr u32 kDxgiBC5Unorm = 83;
constexpr u32 kDxgiBC6HTypeless = 94;
constexpr u32 kDxgiBC6HUf16 = 95;
constexpr u32 kDxgiBC7Typeless = 97;
constexpr u32 kDxgiBC7Unorm = 98;
constexpr u32 kDxgiBC7UnormSrgb = 99;

constexpr u8 kRGB = kChannelR | kChannelG | kChannelB;

constexpr std::array<FormatInfo, 12> kFormats = {{
    {Format::kUnknown, "unknown", 0, 1, 0, 0, false, false},
    {Format::kR8Unorm, "R8_UNORM", kDxgiR8Unorm, 1, 1, kChannelR, false, false},
    {Format::kR8G8Unorm, "R8G8_UNORM", kDxgiR8G8Unorm, 1, 2, kChannelR | kChannelG, false, false},
    {Format::kR8G8B8A8Unorm, "R8G8B8A8_UNORM", kDxgiR8G8B8A8Unorm, 1, 4, kChannelsRGBA, false,
     false},
    {Format::kR16G16B16A16Float, "R16G16B16A16_FLOAT", kDxgiR16G16B16A16Float, 1, 8, kChannelsRGBA,
     false, true},
    {Format::kBC1, "BC1", kDxgiBC1Unorm, 4, 8, kChannelsRGBA, true, false},
    {Format::kBC2, "BC2", kDxgiBC2Unorm, 4, 16, kChannelsRGBA, true, false},
    {Format::kBC3, "BC3", kDxgiBC3Unorm, 4, 16, kChannelsRGBA, true, false},
    {Format::kBC4, "BC4", kDxgiBC4Unorm, 4, 8, kChannelR, true, false},
    {Format::kBC5, "BC5", kDxgiBC5Unorm, 4, 16, kChannelR | kChannelG, true, false},
    {Format::kBC6H, "BC6H", kDxgiBC6HUf16, 4, 16, kRGB, true, true},
    {Format::kBC7, "BC7", kDxgiBC7Unorm, 4, 16, kChannelsRGBA, true, false},
}};

std::string ToUpper(std::string_view text) {
  std::string upper(text);
  std::transform(upper.begin(), upper.end(), upper.begin(),
                 [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
  return upper;
}

using xenos::TextureFormat;

}  // namespace

const FormatInfo& GetFormatInfo(Format format) {
  size_t index = static_cast<size_t>(format);
  if (index >= kFormats.size()) {
    index = 0;
  }
  return kFormats[index];
}

std::optional<Format> ParseFormat(std::string_view name) {
  std::string upper = ToUpper(name);
  if (upper == "BC6") {
    return Format::kBC6H;
  }
  for (const FormatInfo& info : kFormats) {
    if (info.format != Format::kUnknown && upper == info.name) {
      return info.format;
    }
  }
  return std::nullopt;
}

Format FormatFromDxgi(u32 dxgi_format) {
  switch (dxgi_format) {
    case kDxgiR8Unorm:
      return Format::kR8Unorm;
    case kDxgiR8G8Unorm:
      return Format::kR8G8Unorm;
    case kDxgiR8G8B8A8Typeless:
    case kDxgiR8G8B8A8Unorm:
    case kDxgiR8G8B8A8UnormSrgb:
      return Format::kR8G8B8A8Unorm;
    case kDxgiR16G16B16A16Float:
      return Format::kR16G16B16A16Float;
    case kDxgiBC1Typeless:
    case kDxgiBC1Unorm:
    case kDxgiBC1UnormSrgb:
      return Format::kBC1;
    case kDxgiBC2Typeless:
    case kDxgiBC2Unorm:
    case kDxgiBC2UnormSrgb:
      return Format::kBC2;
    case kDxgiBC3Typeless:
    case kDxgiBC3Unorm:
    case kDxgiBC3UnormSrgb:
      return Format::kBC3;
    case kDxgiBC4Typeless:
    case kDxgiBC4Unorm:
      return Format::kBC4;
    case kDxgiBC5Typeless:
    case kDxgiBC5Unorm:
      return Format::kBC5;
    case kDxgiBC6HTypeless:
    case kDxgiBC6HUf16:
      return Format::kBC6H;
    case kDxgiBC7Typeless:
    case kDxgiBC7Unorm:
    case kDxgiBC7UnormSrgb:
      return Format::kBC7;
    default:
      return Format::kUnknown;
  }
}

u64 GetLevelSize(Format format, u32 width, u32 height) {
  const FormatInfo& info = GetFormatInfo(format);
  u64 blocks_x = (std::max(width, 1u) + info.block_size - 1) / info.block_size;
  u64 blocks_y = (std::max(height, 1u) + info.block_size - 1) / info.block_size;
  return blocks_x * blocks_y * info.bytes_per_block;
}

u64 GetSurfaceSize(Format format, u32 width, u32 height, u32 mip_count, u32 array_size) {
  u64 layer_size = 0;
  for (u32 mip = 0; mip < mip_count; ++mip) {
    layer_size += GetLevelSize(format, std::max(width >> mip, 1u), std::max(height >> mip, 1u));
  }
  return layer_size * array_size;
}

u32 GetFullMipCount(u32 width, u32 height) {
  u32 size = std::max(std::max(width, height), 1u);
  u32 count = 1;
  while (size > 1) {
    size >>= 1;
    ++count;
  }
  return count;
}

Format GetDumpFormatForGuest(u32 guest_format) {
  switch (static_cast<TextureFormat>(guest_format)) {
    case TextureFormat::k_8:
    case TextureFormat::k_8_A:
      return Format::kR8Unorm;
    case TextureFormat::k_8_8:
      return Format::kR8G8Unorm;
    case TextureFormat::k_8_8_8_8:
    case TextureFormat::k_8_8_8_8_AS_16_16_16_16:
      return Format::kR8G8B8A8Unorm;
    case TextureFormat::k_16_16_16_16_FLOAT:
      return Format::kR16G16B16A16Float;
    case TextureFormat::k_DXT1:
    case TextureFormat::k_DXT1_AS_16_16_16_16:
      return Format::kBC1;
    case TextureFormat::k_DXT2_3:
    case TextureFormat::k_DXT2_3_AS_16_16_16_16:
      return Format::kBC2;
    case TextureFormat::k_DXT4_5:
    case TextureFormat::k_DXT4_5_AS_16_16_16_16:
      return Format::kBC3;
    case TextureFormat::k_DXT5A:
      return Format::kBC4;
    case TextureFormat::k_DXN:
      return Format::kBC5;
    default:
      return Format::kUnknown;
  }
}

u8 GetGuestChannels(u32 guest_format) {
  Format dump_format = GetDumpFormatForGuest(guest_format);
  if (dump_format != Format::kUnknown) {
    return GetFormatInfo(dump_format).channels;
  }
  const xenos::FormatInfo* info = xenos::FormatInfo::Get(guest_format & 63);
  u8 channels = 0;
  for (u32 i = 0; i < 4; ++i) {
    if (info->component_bits[i]) {
      channels |= static_cast<u8>(1u << i);
    }
  }
  // Formats without fixed point components, such as the float ones, are assumed to be RGBA.
  return channels ? channels : static_cast<u8>(kChannelsRGBA);
}

bool IsGuestFormatFloat(u32 guest_format) {
  switch (static_cast<TextureFormat>(guest_format)) {
    case TextureFormat::k_16_FLOAT:
    case TextureFormat::k_16_16_FLOAT:
    case TextureFormat::k_16_16_16_16_FLOAT:
    case TextureFormat::k_32_FLOAT:
    case TextureFormat::k_32_32_FLOAT:
    case TextureFormat::k_32_32_32_32_FLOAT:
    case TextureFormat::k_32_32_32_FLOAT:
    case TextureFormat::k_10_11_11:
    case TextureFormat::k_11_11_10:
    case TextureFormat::k_10_11_11_AS_16_16_16_16:
    case TextureFormat::k_11_11_10_AS_16_16_16_16:
      return true;
    default:
      return false;
  }
}

const char* GetGuestFormatName(u32 guest_format) {
  if (guest_format >= 64) {
    return "invalid";
  }
  return xenos::FormatInfo::Get(guest_format)->name;
}

std::optional<u32> ParseGuestFormatName(std::string_view name) {
  for (u32 i = 0; i < 64; ++i) {
    if (name == GetGuestFormatName(i)) {
      return i;
    }
  }
  return std::nullopt;
}

std::string_view CheckFormatCompatibility(Format pack_format, u32 guest_format) {
  if (!IsPackFormat(pack_format)) {
    return "only BC1 to BC7 can be used in a replacement pack";
  }
  const FormatInfo& info = GetFormatInfo(pack_format);
  if (info.hdr && !IsGuestFormatFloat(guest_format)) {
    return "BC6H holds unnormalized HDR values and only replaces floating point guest formats";
  }
  u8 guest_channels = GetGuestChannels(guest_format);
  if (info.hdr) {
    // BC6H has no alpha and reads it as 1. The pack tool refuses sources with non opaque alpha.
    guest_channels &= static_cast<u8>(~kChannelA);
  }
  if ((guest_channels & info.channels) != guest_channels) {
    return "the replacement format lacks components the guest format provides";
  }
  return {};
}

}  // namespace rex::gpu::custom_texture
