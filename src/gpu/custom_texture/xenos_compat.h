/**
 * @file        gpu/custom_texture/xenos_compat.h
 * @brief       Xenos names used by the custom texture library
 *
 * The library's format table and layout code are written against the names of the Xenos helpers
 * in rex::xenos (include/rex/xenos). This header gives the library its own xenos namespace over
 * those helpers, so the library's sources do not depend on the GPU driver code.
 *
 * The format table (name, block size, bits and component widths) is the same one the rex-texpack
 * tool uses. Format names are written into dump manifests and packs, so they must not change.
 */

#pragma once

#include <cstdint>

#include <rex/types.h>
#include <rex/xenos/format.h>
#include <rex/xenos/texture.h>

namespace rex::gpu::custom_texture::xenos {

using namespace ::rex::xenos;

enum class FormatType : u8 {
  kResolvable,
  kUncompressed,
  kCompressed,
};

struct FormatInfo {
  ::rex::xenos::TextureFormat format;
  const char* name;
  FormatType type;
  u32 block_width;
  u32 block_height;
  u32 bits_per_pixel;
  u8 component_bits[4];
  bool fixed;

  u32 GetBytesPerBlock() const { return block_width * block_height * bits_per_pixel / 8; }

  static const FormatInfo* Get(u32 gpu_format);
  static const FormatInfo* Get(::rex::xenos::TextureFormat format) {
    return Get(static_cast<u32>(format));
  }
};

using GuestTextureLayout = ::rex::xenos::GuestTextureLayout;
using ::rex::xenos::GetGuestTextureLayout;
using ::rex::xenos::GetPackedMipOffset;
using ::rex::xenos::GetTiledOffset2D;

}  // namespace rex::gpu::custom_texture::xenos
