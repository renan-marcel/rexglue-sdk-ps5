/**
 * @file        gpu/xenos/custom_texture/dds.cpp
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "gpu/xenos/custom_texture/dds.h"

#include <algorithm>
#include <cstring>
#include <format>

namespace rex::gpu::custom_texture {

namespace {

constexpr u32 MakeFourCC(char a, char b, char c, char d) {
  return static_cast<u32>(static_cast<u8>(a)) | (static_cast<u32>(static_cast<u8>(b)) << 8) |
         (static_cast<u32>(static_cast<u8>(c)) << 16) |
         (static_cast<u32>(static_cast<u8>(d)) << 24);
}

constexpr u32 kMagic = MakeFourCC('D', 'D', 'S', ' ');
constexpr u32 kHeaderSize = 124;
constexpr u32 kDx10HeaderSize = 20;

constexpr u32 kFlagCaps = 0x1;
constexpr u32 kFlagHeight = 0x2;
constexpr u32 kFlagWidth = 0x4;
constexpr u32 kFlagPitch = 0x8;
constexpr u32 kFlagPixelFormat = 0x1000;
constexpr u32 kFlagMipMapCount = 0x20000;
constexpr u32 kFlagLinearSize = 0x80000;
constexpr u32 kFlagDepth = 0x800000;

constexpr u32 kPfAlphaPixels = 0x1;
constexpr u32 kPfFourCC = 0x4;
constexpr u32 kPfRgb = 0x40;
constexpr u32 kPfLuminance = 0x20000;

constexpr u32 kCapsComplex = 0x8;
constexpr u32 kCapsTexture = 0x1000;
constexpr u32 kCapsMipMap = 0x400000;
constexpr u32 kCaps2Cubemap = 0x200;
constexpr u32 kCaps2CubemapAllFaces = 0xFC00;
constexpr u32 kCaps2Volume = 0x200000;

constexpr u32 kDx10DimensionTexture2D = 3;
constexpr u32 kDx10MiscTextureCube = 0x4;

constexpr u32 kD3dFmtA16B16G16R16F = 113;

u32 ReadU32(std::span<const u8> data, size_t offset) {
  return static_cast<u32>(data[offset]) | (static_cast<u32>(data[offset + 1]) << 8) |
         (static_cast<u32>(data[offset + 2]) << 16) | (static_cast<u32>(data[offset + 3]) << 24);
}

void WriteU32(std::vector<u8>& data, size_t offset, u32 value) {
  for (size_t i = 0; i < 4; ++i) {
    data[offset + i] = static_cast<u8>(value >> (8 * i));
  }
}

// Offsets within the file, after the magic.
constexpr size_t kOffFlags = 8;
constexpr size_t kOffHeight = 12;
constexpr size_t kOffWidth = 16;
constexpr size_t kOffPitch = 20;
constexpr size_t kOffDepth = 24;
constexpr size_t kOffMipCount = 28;
constexpr size_t kOffPfSize = 76;
constexpr size_t kOffPfFlags = 80;
constexpr size_t kOffPfFourCC = 84;
constexpr size_t kOffPfBitCount = 88;
constexpr size_t kOffPfRMask = 92;
constexpr size_t kOffPfGMask = 96;
constexpr size_t kOffPfBMask = 100;
constexpr size_t kOffPfAMask = 104;
constexpr size_t kOffCaps = 108;
constexpr size_t kOffCaps2 = 112;
constexpr size_t kOffDx10 = 4 + kHeaderSize;

}  // namespace

u64 DdsImage::GetSubresourceOffset(u32 layer, u32 mip) const {
  u64 layer_size = GetSurfaceSize(format, width, height, mip_count, 1);
  u64 offset = layer_size * layer;
  for (u32 level = 0; level < mip; ++level) {
    offset += GetSubresourceSize(level);
  }
  return offset;
}

std::expected<DdsImage, std::string> ParseDds(std::span<const u8> file) {
  if (file.size() < 4 + kHeaderSize || ReadU32(file, 0) != kMagic) {
    return std::unexpected("not a DDS file");
  }
  if (ReadU32(file, 4) != kHeaderSize || ReadU32(file, kOffPfSize) != 32) {
    return std::unexpected("malformed DDS header");
  }
  DdsImage image;
  u32 flags = ReadU32(file, kOffFlags);
  image.height = ReadU32(file, kOffHeight);
  image.width = ReadU32(file, kOffWidth);
  u32 depth = ReadU32(file, kOffDepth);
  image.mip_count = (flags & kFlagMipMapCount) ? std::max(ReadU32(file, kOffMipCount), 1u) : 1u;
  u32 caps2 = ReadU32(file, kOffCaps2);
  if ((caps2 & kCaps2Volume) || ((flags & kFlagDepth) && depth > 1)) {
    return std::unexpected("volume textures are not supported");
  }
  if (image.width == 0 || image.height == 0 || image.width > 65536 || image.height > 65536) {
    return std::unexpected(std::format("invalid size {}x{}", image.width, image.height));
  }
  if (image.mip_count > GetFullMipCount(image.width, image.height)) {
    return std::unexpected(std::format("{} levels exceed the full chain of a {}x{} image",
                                       image.mip_count, image.width, image.height));
  }

  u32 pf_flags = ReadU32(file, kOffPfFlags);
  u32 four_cc = ReadU32(file, kOffPfFourCC);
  size_t data_offset = 4 + kHeaderSize;
  bool swap_red_blue = false;
  if ((pf_flags & kPfFourCC) && four_cc == MakeFourCC('D', 'X', '1', '0')) {
    if (file.size() < kOffDx10 + kDx10HeaderSize) {
      return std::unexpected("truncated DX10 header");
    }
    u32 dxgi_format = ReadU32(file, kOffDx10);
    u32 resource_dimension = ReadU32(file, kOffDx10 + 4);
    u32 misc_flag = ReadU32(file, kOffDx10 + 8);
    u32 array_size = ReadU32(file, kOffDx10 + 12);
    if (resource_dimension != kDx10DimensionTexture2D) {
      return std::unexpected("only 2D DDS resources are supported");
    }
    image.format = FormatFromDxgi(dxgi_format);
    if (image.format == Format::kUnknown) {
      return std::unexpected(std::format("unsupported DXGI format {}", dxgi_format));
    }
    image.is_cube = (misc_flag & kDx10MiscTextureCube) != 0;
    image.array_size = std::max(array_size, 1u) * (image.is_cube ? 6 : 1);
    data_offset += kDx10HeaderSize;
  } else {
    if (caps2 & kCaps2Cubemap) {
      if ((caps2 & kCaps2CubemapAllFaces) != kCaps2CubemapAllFaces) {
        return std::unexpected("cube maps must have all 6 faces");
      }
      image.is_cube = true;
      image.array_size = 6;
    }
    if (pf_flags & kPfFourCC) {
      switch (four_cc) {
        case MakeFourCC('D', 'X', 'T', '1'):
          image.format = Format::kBC1;
          break;
        case MakeFourCC('D', 'X', 'T', '2'):
        case MakeFourCC('D', 'X', 'T', '3'):
          image.format = Format::kBC2;
          break;
        case MakeFourCC('D', 'X', 'T', '4'):
        case MakeFourCC('D', 'X', 'T', '5'):
          image.format = Format::kBC3;
          break;
        case MakeFourCC('A', 'T', 'I', '1'):
        case MakeFourCC('B', 'C', '4', 'U'):
          image.format = Format::kBC4;
          break;
        case MakeFourCC('A', 'T', 'I', '2'):
        case MakeFourCC('B', 'C', '5', 'U'):
          image.format = Format::kBC5;
          break;
        case kD3dFmtA16B16G16R16F:
          image.format = Format::kR16G16B16A16Float;
          break;
        default:
          return std::unexpected(std::format("unsupported FourCC 0x{:08x}", four_cc));
      }
    } else {
      u32 bit_count = ReadU32(file, kOffPfBitCount);
      u32 r_mask = ReadU32(file, kOffPfRMask);
      u32 g_mask = ReadU32(file, kOffPfGMask);
      u32 b_mask = ReadU32(file, kOffPfBMask);
      u32 a_mask = ReadU32(file, kOffPfAMask);
      if ((pf_flags & (kPfRgb | kPfLuminance)) && bit_count == 8 && r_mask == 0xFF) {
        image.format = Format::kR8Unorm;
      } else if ((pf_flags & kPfRgb) && bit_count == 32 && g_mask == 0xFF00 &&
                 ((r_mask == 0xFF && b_mask == 0xFF0000) ||
                  (r_mask == 0xFF0000 && b_mask == 0xFF)) &&
                 (!(pf_flags & kPfAlphaPixels) || a_mask == 0xFF000000u)) {
        image.format = Format::kR8G8B8A8Unorm;
        swap_red_blue = r_mask == 0xFF0000;
        if (!(pf_flags & kPfAlphaPixels)) {
          return std::unexpected("32 bit DDS without alpha is not supported, add an alpha channel");
        }
      } else {
        return std::unexpected("unsupported uncompressed DDS pixel format");
      }
    }
  }

  u64 expected_size = image.GetExpectedDataSize();
  if (file.size() - data_offset < expected_size) {
    return std::unexpected(std::format("truncated data: {} bytes, {} expected",
                                       file.size() - data_offset, expected_size));
  }
  image.data.assign(file.begin() + static_cast<std::ptrdiff_t>(data_offset),
                    file.begin() + static_cast<std::ptrdiff_t>(data_offset + expected_size));
  if (swap_red_blue) {
    for (size_t i = 0; i + 3 < image.data.size(); i += 4) {
      std::swap(image.data[i], image.data[i + 2]);
    }
  }
  return image;
}

std::expected<std::vector<u8>, std::string> WriteDds(const DdsImage& image) {
  const FormatInfo& info = GetFormatInfo(image.format);
  if (image.format == Format::kUnknown || image.width == 0 || image.height == 0 ||
      image.mip_count == 0 || image.array_size == 0) {
    return std::unexpected("invalid image description");
  }
  if (image.is_cube && image.array_size % 6) {
    return std::unexpected("cube map layer count is not a multiple of 6");
  }
  if (image.data.size() != image.GetExpectedDataSize()) {
    return std::unexpected(std::format("data is {} bytes, {} expected", image.data.size(),
                                       image.GetExpectedDataSize()));
  }
  std::vector<u8> file(kOffDx10 + kDx10HeaderSize, 0);
  WriteU32(file, 0, kMagic);
  WriteU32(file, 4, kHeaderSize);
  u32 flags = kFlagCaps | kFlagHeight | kFlagWidth | kFlagPixelFormat;
  flags |= info.compressed ? kFlagLinearSize : kFlagPitch;
  if (image.mip_count > 1) {
    flags |= kFlagMipMapCount;
  }
  WriteU32(file, kOffFlags, flags);
  WriteU32(file, kOffHeight, image.height);
  WriteU32(file, kOffWidth, image.width);
  u32 pitch_or_linear_size =
      info.compressed ? static_cast<u32>(GetLevelSize(image.format, image.width, image.height))
                      : image.width * info.bytes_per_block;
  WriteU32(file, kOffPitch, pitch_or_linear_size);
  WriteU32(file, kOffMipCount, image.mip_count);
  WriteU32(file, kOffPfSize, 32);
  WriteU32(file, kOffPfFlags, kPfFourCC);
  WriteU32(file, kOffPfFourCC, MakeFourCC('D', 'X', '1', '0'));
  u32 caps = kCapsTexture;
  if (image.mip_count > 1) {
    caps |= kCapsComplex | kCapsMipMap;
  }
  if (image.is_cube || image.array_size > 1) {
    caps |= kCapsComplex;
  }
  WriteU32(file, kOffCaps, caps);
  WriteU32(file, kOffCaps2, image.is_cube ? (kCaps2Cubemap | kCaps2CubemapAllFaces) : 0);
  WriteU32(file, kOffDx10, info.dxgi_format);
  WriteU32(file, kOffDx10 + 4, kDx10DimensionTexture2D);
  WriteU32(file, kOffDx10 + 8, image.is_cube ? kDx10MiscTextureCube : 0);
  WriteU32(file, kOffDx10 + 12, image.is_cube ? image.array_size / 6 : image.array_size);
  file.insert(file.end(), image.data.begin(), image.data.end());
  return file;
}

}  // namespace rex::gpu::custom_texture
