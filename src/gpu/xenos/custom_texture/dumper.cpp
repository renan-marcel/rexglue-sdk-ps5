/**
 * @file        gpu/xenos/custom_texture/dumper.cpp
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "gpu/xenos/custom_texture/dumper.h"

#include <bit>
#include <cstring>
#include <format>
#include <vector>

#include <rex/xenos/fetch.h>
#include <rex/xenos/format.h>
#include <rex/xenos/texture.h>

#include "gpu/xenos/custom_texture/bc_codec.h"
#include "gpu/xenos/custom_texture/file_io.h"

namespace rex::gpu::custom_texture {

namespace {

/**
 * Swaps guest memory by the endian mode, whole words from the 4 KB aligned base, as the load
 * shaders do. A trailing partial word is copied unswapped.
 */
std::vector<u8> SwapGuestData(xenos::Endian endian, std::span<const u8> data) {
  std::vector<u8> out(data.begin(), data.end());
  size_t size = out.size();
  switch (endian) {
    case xenos::Endian::k8in16:
      for (size_t i = 0; i + 2 <= size; i += 2) {
        std::swap(out[i], out[i + 1]);
      }
      break;
    case xenos::Endian::k8in32:
      for (size_t i = 0; i + 4 <= size; i += 4) {
        std::swap(out[i], out[i + 3]);
        std::swap(out[i + 1], out[i + 2]);
      }
      break;
    case xenos::Endian::k16in32:
      for (size_t i = 0; i + 4 <= size; i += 4) {
        std::swap(out[i], out[i + 2]);
        std::swap(out[i + 1], out[i + 3]);
      }
      break;
    default:
      break;
  }
  return out;
}

}  // namespace

std::expected<DdsImage, std::string> ExtractGuestBaseLevel(const GuestTextureDesc& desc,
                                                           std::span<const u8> guest_base_data) {
  if (desc.format >= 64) {
    return std::unexpected("invalid guest format");
  }
  Format format = GetDumpFormatForGuest(desc.format);
  if (format == Format::kUnknown) {
    return std::unexpected(
        std::format("guest format {} has no dump format", GetGuestFormatName(desc.format)));
  }
  auto dimension = static_cast<xenos::DataDimension>(desc.dimension);
  if (dimension == xenos::DataDimension::k3D) {
    return std::unexpected("3D textures are not dumped");
  }
  if (!desc.width || !desc.height || !desc.depth_or_array_size) {
    return std::unexpected("empty texture");
  }
  auto guest_format = static_cast<xenos::TextureFormat>(desc.format);
  const xenos::FormatInfo* format_info = xenos::FormatInfo::Get(guest_format);
  u32 bytes_per_block = format_info->GetBytesPerBlock();
  if (bytes_per_block != GetFormatInfo(format).bytes_per_block ||
      format_info->block_width != GetFormatInfo(format).block_size) {
    return std::unexpected("guest and dump block sizes differ");
  }
  u32 bytes_per_block_log2 = static_cast<u32>(std::countr_zero(bytes_per_block));
  xenos::GuestTextureLayout layout = xenos::GetGuestTextureLayout(
      dimension, desc.pitch, desc.width, desc.height, desc.depth_or_array_size, desc.tiled,
      guest_format, desc.packed_mips, true, desc.mip_max_level);
  if (guest_base_data.size() < layout.base.level_data_extent_bytes) {
    return std::unexpected(std::format("guest data is {} bytes, the base level needs {}",
                                       guest_base_data.size(),
                                       layout.base.level_data_extent_bytes));
  }

  // Swap whole words before untiling, so formats smaller than the swap unit stay correct.
  std::vector<u8> swapped =
      SwapGuestData(static_cast<xenos::Endian>(desc.endianness), guest_base_data);

  u32 offset_x = 0, offset_y = 0, offset_z = 0;
  if (layout.packed_level == 0) {
    xenos::GetPackedMipOffset(desc.width, desc.height, 1, guest_format, 0, offset_x, offset_y,
                              offset_z);
  }
  u32 blocks_x = (desc.width + format_info->block_width - 1) / format_info->block_width;
  u32 blocks_y = (desc.height + format_info->block_height - 1) / format_info->block_height;
  u32 row_pitch_bytes = layout.base.row_pitch_bytes;
  u32 pitch_blocks = row_pitch_bytes / bytes_per_block;

  DdsImage image;
  image.format = format;
  image.width = desc.width;
  image.height = desc.height;
  image.array_size = desc.depth_or_array_size;
  image.is_cube = dimension == xenos::DataDimension::kCube;
  image.mip_count = 1;
  image.data.resize(image.GetExpectedDataSize());
  u8* out = image.data.data();
  for (u32 layer = 0; layer < image.array_size; ++layer) {
    u64 layer_offset = static_cast<u64>(layer) * layout.base.array_layer_stride_bytes;
    for (u32 by = 0; by < blocks_y; ++by) {
      for (u32 bx = 0; bx < blocks_x; ++bx) {
        i64 offset;
        if (desc.tiled) {
          offset = xenos::GetTiledOffset2D(static_cast<i32>(bx + offset_x),
                                           static_cast<i32>(by + offset_y), pitch_blocks,
                                           bytes_per_block_log2);
        } else {
          offset = static_cast<i64>(by + offset_y) * row_pitch_bytes +
                   static_cast<i64>(bx + offset_x) * bytes_per_block;
        }
        offset += static_cast<i64>(layer_offset);
        if (offset < 0 || static_cast<u64>(offset) + bytes_per_block > swapped.size()) {
          return std::unexpected(
              std::format("block {},{} of layer {} is outside the guest data", bx, by, layer));
        }
        std::memcpy(out, swapped.data() + offset, bytes_per_block);
        out += bytes_per_block;
      }
    }
  }
  return image;
}

const char* GetDumpStatusName(DumpStatus status) {
  switch (status) {
    case DumpStatus::kDumped:
      return "dumped";
    case DumpStatus::kDuplicate:
      return "duplicate";
    case DumpStatus::kUnsupportedFormat:
      return "unsupported format";
    case DumpStatus::kUnsupportedDimension:
      return "unsupported dimension";
    case DumpStatus::kLimitReached:
      return "limit reached";
    case DumpStatus::kInvalidData:
      return "invalid data";
    case DumpStatus::kIoError:
      return "I/O error";
  }
  return "unknown";
}

std::expected<u32, std::string> TextureDumper::Initialize() {
  std::lock_guard lock(mutex_);
  std::error_code error;
  std::filesystem::create_directories(options_.directory, error);
  if (error) {
    return std::unexpected(
        std::format("cannot create {}: {}", options_.directory.string(), error.message()));
  }
  RemoveStaleTempFiles(options_.directory);
  dumped_.clear();
  for (std::filesystem::directory_iterator it(options_.directory, error), end; !error && it != end;
       it.increment(error)) {
    const std::filesystem::path& path = it->path();
    if (path.extension() != ".toml") {
      continue;
    }
    auto id = ParseTextureId(path.stem().string());
    // The size check is enough at start up, the pack tool verifies the hashes.
    if (id && ValidateDump(options_.directory, *id, false)) {
      dumped_.insert(*id);
    }
  }
  return static_cast<u32>(dumped_.size());
}

bool TextureDumper::IsDumped(u64 id) const {
  std::lock_guard lock(mutex_);
  return dumped_.contains(id);
}

std::expected<DumpManifest, std::string> TextureDumper::ValidateDump(
    const std::filesystem::path& directory, u64 id, bool check_hash) {
  std::string stem = FormatTextureId(id);
  auto text = ReadWholeFile(directory / (stem + ".toml"));
  if (!text) {
    return std::unexpected(text.error());
  }
  auto manifest = ParseDumpManifest(
      std::string_view(reinterpret_cast<const char*>(text->data()), text->size()));
  if (!manifest) {
    return std::unexpected(std::format("{}.toml: {}", stem, manifest.error()));
  }
  if (manifest->id != id) {
    return std::unexpected(std::format("{}.toml names id {}", stem, FormatTextureId(manifest->id)));
  }
  std::filesystem::path image_path = directory / manifest->file;
  std::error_code error;
  u64 size = std::filesystem::file_size(image_path, error);
  if (error || size != manifest->data_size) {
    return std::unexpected(std::format("{}: missing or {} bytes, {} expected", manifest->file,
                                       error ? 0 : size, manifest->data_size));
  }
  if (check_hash) {
    auto data = ReadWholeFile(image_path);
    if (!data) {
      return std::unexpected(data.error());
    }
    if (HashBytes(*data) != manifest->data_hash) {
      return std::unexpected(std::format("{}: hash does not match the manifest", manifest->file));
    }
  }
  return manifest;
}

DumpResult TextureDumper::Dump(const GuestTextureDesc& desc, std::span<const u8> guest_base_data,
                               u64 id) {
  {
    std::lock_guard lock(mutex_);
    if (dumped_.contains(id)) {
      return {DumpStatus::kDuplicate, {}};
    }
    if (refused_.contains(id)) {
      return {DumpStatus::kDuplicate, "previously refused"};
    }
    if (options_.max_count && dumped_this_session_ >= options_.max_count) {
      return {DumpStatus::kLimitReached,
              std::format("the limit of {} dumps per session is reached", options_.max_count)};
    }
  }
  auto refuse = [&](DumpStatus status, std::string message) {
    std::lock_guard lock(mutex_);
    refused_.insert(id);
    return DumpResult{status, std::move(message)};
  };
  if (desc.dimension == static_cast<u32>(xenos::DataDimension::k3D)) {
    return refuse(DumpStatus::kUnsupportedDimension, "3D textures are not dumped");
  }
  if (GetDumpFormatForGuest(desc.format) == Format::kUnknown) {
    return refuse(DumpStatus::kUnsupportedFormat,
                  std::format("guest format {} has no lossless dump format",
                              GetGuestFormatName(desc.format)));
  }
  auto image = ExtractGuestBaseLevel(desc, guest_base_data);
  if (!image) {
    return refuse(DumpStatus::kInvalidData, image.error());
  }
  auto dds = WriteDds(*image);
  if (!dds) {
    return refuse(DumpStatus::kInvalidData, dds.error());
  }

  std::string stem = FormatTextureId(id);
  DumpManifest manifest;
  manifest.id = id;
  manifest.guest = desc;
  manifest.format = image->format;
  manifest.file = stem + ".dds";
  manifest.width = image->width;
  manifest.height = image->height;
  manifest.array_size = image->array_size;
  manifest.mip_levels = 1;
  manifest.cube = image->is_cube;
  manifest.data_size = dds->size();
  manifest.data_hash = HashBytes(*dds);

  u64 bytes_written = 0;
  if (auto written = WriteFileAtomic(options_.directory / manifest.file, *dds); !written) {
    return {DumpStatus::kIoError, written.error()};
  }
  bytes_written += dds->size();
  if (options_.write_preview) {
    // Layers stack vertically, the preview is the whole image a tool edits.
    u64 layer_size = image->GetSubresourceSize(0);
    std::vector<u8> preview_rgba;
    bool previewable = true;
    for (u32 layer = 0; layer < image->array_size && previewable; ++layer) {
      auto rgba = DecodeLevelToRgba8(
          image->format, image->width, image->height,
          std::span<const u8>(image->data)
              .subspan(static_cast<size_t>(layer * layer_size), static_cast<size_t>(layer_size)));
      previewable = rgba.has_value();
      if (previewable) {
        preview_rgba.insert(preview_rgba.end(), rgba->begin(), rgba->end());
      }
    }
    if (previewable) {
      std::vector<u8> png =
          EncodePngRgba8(image->width, image->height * image->array_size, preview_rgba);
      manifest.preview = stem + ".png";
      if (auto written = WriteFileAtomic(options_.directory / manifest.preview, png); !written) {
        return {DumpStatus::kIoError, written.error()};
      }
      bytes_written += png.size();
    }
  }
  std::string manifest_text = SerializeDumpManifest(manifest);
  if (auto written = WriteFileAtomic(options_.directory / (stem + ".toml"), manifest_text);
      !written) {
    return {DumpStatus::kIoError, written.error()};
  }
  bytes_written += manifest_text.size();
  std::lock_guard lock(mutex_);
  dumped_.insert(id);
  ++dumped_this_session_;
  return {DumpStatus::kDumped, {}, bytes_written};
}

}  // namespace rex::gpu::custom_texture
