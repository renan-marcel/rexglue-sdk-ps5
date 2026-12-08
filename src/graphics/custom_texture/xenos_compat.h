/**
 * @file        graphics/custom_texture/xenos_compat.h
 * @brief       Main-branch Xenos names for the custom texture backport
 *
 * The custom texture library comes from the ReXGlue main branch, where the Xenos texture helpers
 * live in rex::xenos. On this base (v0.10.0) they are rex::graphics::xenos (enums) and
 * rex::graphics::texture_util (layout). This header gives the library the main names, so its
 * sources stay as close to main as possible.
 *
 * The format table is main's (name, block size, bits and component widths), copied verbatim:
 * format names are written into dump manifests and packs, so they must match main exactly for
 * packs built by main's rex-texpack to load here, and dumps made here to build there.
 */

#pragma once

#include <cstdint>

#include <rex/graphics/pipeline/texture/util.h>
#include <rex/graphics/xenos.h>
#include <rex/types.h>

namespace rex::graphics::custom_texture::xenos {

using namespace ::rex::graphics::xenos;

enum class FormatType : u8 {
  kResolvable,
  kUncompressed,
  kCompressed,
};

struct FormatInfo {
  ::rex::graphics::xenos::TextureFormat format;
  const char* name;
  FormatType type;
  u32 block_width;
  u32 block_height;
  u32 bits_per_pixel;
  u8 component_bits[4];
  bool fixed;

  u32 GetBytesPerBlock() const { return block_width * block_height * bits_per_pixel / 8; }

  static const FormatInfo* Get(u32 gpu_format);
  static const FormatInfo* Get(::rex::graphics::xenos::TextureFormat format) {
    return Get(static_cast<u32>(format));
  }
};

using GuestTextureLayout = ::rex::graphics::texture_util::TextureGuestLayout;
using ::rex::graphics::texture_util::GetGuestTextureLayout;
using ::rex::graphics::texture_util::GetPackedMipOffset;
using ::rex::graphics::texture_util::GetTiledOffset2D;

}  // namespace rex::graphics::custom_texture::xenos
