/**
 * @file        gpu/xenos/custom_texture/formats.h
 * @brief       Pixel formats of custom texture dumps and replacement packs
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <optional>
#include <string_view>

#include <rex/types.h>

namespace rex::gpu::custom_texture {

/**
 * Formats a dump or a pack can hold. The values are stable, they are not written to files: files
 * use the names from GetFormatName.
 */
enum class Format : u8 {
  kUnknown,
  // Uncompressed, used by dumps and as tool input.
  kR8Unorm,
  kR8G8Unorm,
  kR8G8B8A8Unorm,
  kR16G16B16A16Float,
  // Block compressed, used by dumps (BC1 to BC5) and by packs (all).
  kBC1,  /**< RGB with 1 bit alpha, 8 bytes per 4x4 block. */
  kBC2,  /**< RGB with explicit 4 bit alpha. */
  kBC3,  /**< RGB with interpolated alpha. */
  kBC4,  /**< One unsigned channel. */
  kBC5,  /**< Two unsigned channels, normal maps. */
  kBC6H, /**< Unsigned half float RGB, HDR, no alpha. */
  kBC7,  /**< High quality RGB or RGBA. */
};

/** Component bits a format stores, read before the guest swizzle. */
enum ChannelMask : u8 {
  kChannelR = 1 << 0,
  kChannelG = 1 << 1,
  kChannelB = 1 << 2,
  kChannelA = 1 << 3,
  kChannelsRGBA = kChannelR | kChannelG | kChannelB | kChannelA,
};

struct FormatInfo {
  Format format;
  const char* name;
  u32 dxgi_format;     /**< DXGI_FORMAT value used in the DDS DX10 header. */
  u32 block_size;      /**< Texels per block side, 4 for BC and 1 otherwise. */
  u32 bytes_per_block; /**< Bytes per block, or per texel for uncompressed formats. */
  u8 channels;         /**< ChannelMask of the stored components. */
  bool compressed;
  bool hdr; /**< Values can exceed 1, only for floating point data. */
};

const FormatInfo& GetFormatInfo(Format format);
inline const char* GetFormatName(Format format) {
  return GetFormatInfo(format).name;
}

/** Parses a name as written by GetFormatName, case insensitive, also BC6 for BC6H. */
std::optional<Format> ParseFormat(std::string_view name);

/** Maps a DXGI_FORMAT, UNORM and UNORM_SRGB typeless variants included, or kUnknown. */
Format FormatFromDxgi(u32 dxgi_format);

/** True for a format a replacement pack may use: BC1 to BC7. */
constexpr bool IsPackFormat(Format format) {
  return format >= Format::kBC1 && format <= Format::kBC7;
}

/** Bytes of one level of one layer. Width and height are in texels and at least 1. */
u64 GetLevelSize(Format format, u32 width, u32 height);

/** Bytes of a complete subresource chain: array_size layers of mip_count levels each. */
u64 GetSurfaceSize(Format format, u32 width, u32 height, u32 mip_count, u32 array_size);

/** Number of levels of a full chain down to 1x1. */
u32 GetFullMipCount(u32 width, u32 height);

/**
 * Format a dump stores for a guest format, kUnknown when the guest format has no lossless
 * mapping. The dump keeps the guest data, endian swapped and untiled, bit exact.
 *
 * @param guest_format xenos::TextureFormat value.
 */
Format GetDumpFormatForGuest(u32 guest_format);

/**
 * Components the guest format provides after the host conversion, which a replacement must also
 * provide since the guest swizzle may read any of them. BC6H is exempt from providing alpha.
 */
u8 GetGuestChannels(u32 guest_format);

/** True for guest formats that hold floating point data and may take HDR replacements. */
bool IsGuestFormatFloat(u32 guest_format);

/** Name of a xenos::TextureFormat value, for manifests and messages. */
const char* GetGuestFormatName(u32 guest_format);

/** Parses a name from GetGuestFormatName. */
std::optional<u32> ParseGuestFormatName(std::string_view name);

/**
 * Reason a pack format cannot replace a guest format, or empty when it can. A format replaces a
 * guest format when it provides at least every component the guest format provides, and only
 * floating point guest formats take BC6H, since its values are not normalized.
 */
std::string_view CheckFormatCompatibility(Format pack_format, u32 guest_format);

}  // namespace rex::gpu::custom_texture
