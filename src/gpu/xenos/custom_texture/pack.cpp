/**
 * @file        gpu/xenos/custom_texture/pack.cpp
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "gpu/xenos/custom_texture/pack.h"

#include <format>

#include "gpu/xenos/custom_texture/file_io.h"

namespace rex::gpu::custom_texture {

namespace {

constexpr u32 kDimension1D = 0;
constexpr u32 kDimension2D = 1;
constexpr u32 kDimension3D = 2;
constexpr u32 kDimensionCube = 3;

std::unexpected<ReplacementError> Fail(ReplacementStatus status, std::string reason) {
  return std::unexpected(ReplacementError{status, std::move(reason)});
}

}  // namespace

const char* GetReplacementStatusName(ReplacementStatus status) {
  switch (status) {
    case ReplacementStatus::kApplied:
      return "applied";
    case ReplacementStatus::kNotInPack:
      return "not in pack";
    case ReplacementStatus::kGuestMismatch:
      return "guest mismatch";
    case ReplacementStatus::kUnsupportedTexture:
      return "unsupported texture";
    case ReplacementStatus::kIncompatibleFormat:
      return "incompatible format";
    case ReplacementStatus::kUnsupportedFormat:
      return "format unsupported by the device";
    case ReplacementStatus::kTooLarge:
      return "too large";
    case ReplacementStatus::kMemoryLimit:
      return "memory limit";
    case ReplacementStatus::kInvalidEntry:
      return "invalid entry";
    case ReplacementStatus::kCorruptData:
      return "corrupt data";
    case ReplacementStatus::kAllocationFailed:
      return "allocation failed";
  }
  return "unknown";
}

u64 GetEntryImageSize(const PackEntry& entry) {
  return GetSurfaceSize(entry.format, entry.width, entry.height, entry.mip_levels,
                        entry.array_size);
}

std::expected<void, ReplacementError> ValidateEntry(const PackEntry& entry,
                                                    const GuestTextureDesc& guest,
                                                    const FormatSupport& support,
                                                    const ReplacementLimits& limits,
                                                    u64 memory_used_bytes) {
  if (guest.dimension == kDimension3D) {
    return Fail(ReplacementStatus::kUnsupportedTexture, "3D textures cannot be replaced");
  }
  if (guest.dimension != kDimension1D && guest.dimension != kDimension2D &&
      guest.dimension != kDimensionCube) {
    return Fail(ReplacementStatus::kUnsupportedTexture, "unknown texture dimension");
  }
  // 1D textures are 2D textures one texel high on the host.
  auto normalize = [](u32 dimension) {
    return dimension == kDimension1D ? kDimension2D : dimension;
  };
  if (entry.guest_format != guest.format ||
      normalize(entry.guest_dimension) != normalize(guest.dimension) ||
      entry.guest_width != guest.width || entry.guest_height != guest.height ||
      entry.guest_array_size != guest.depth_or_array_size) {
    return Fail(
        ReplacementStatus::kGuestMismatch,
        std::format("entry describes a {} {} {}x{}x{} texture, the guest has {} {} {}x{}x{}",
                    GetGuestFormatName(entry.guest_format), GetDimensionName(entry.guest_dimension),
                    entry.guest_width, entry.guest_height, entry.guest_array_size,
                    GetGuestFormatName(guest.format), GetDimensionName(guest.dimension),
                    guest.width, guest.height, guest.depth_or_array_size));
  }
  bool guest_cube = guest.dimension == kDimensionCube;
  if (entry.cube != guest_cube || entry.array_size != guest.depth_or_array_size ||
      (entry.cube && entry.array_size != 6)) {
    return Fail(ReplacementStatus::kInvalidEntry,
                "the layers or the cube flag differ from the guest texture");
  }
  if (!entry.width || !entry.height || !entry.mip_levels ||
      entry.mip_levels > GetFullMipCount(entry.width, entry.height)) {
    return Fail(ReplacementStatus::kInvalidEntry,
                std::format("invalid size {}x{} with {} levels", entry.width, entry.height,
                            entry.mip_levels));
  }
  // Same aspect ratio, so texture coordinates keep addressing the same content.
  if (static_cast<u64>(entry.width) * guest.height !=
      static_cast<u64>(entry.height) * guest.width) {
    return Fail(ReplacementStatus::kInvalidEntry,
                std::format("{}x{} does not keep the {}x{} aspect ratio", entry.width, entry.height,
                            guest.width, guest.height));
  }
  if (entry.cube && entry.width != entry.height) {
    return Fail(ReplacementStatus::kInvalidEntry, "cube faces must be square");
  }
  if (std::string_view reason = CheckFormatCompatibility(entry.format, guest.format);
      !reason.empty()) {
    return Fail(ReplacementStatus::kIncompatibleFormat,
                std::format("{} for {}: {}", GetFormatName(entry.format),
                            GetGuestFormatName(guest.format), reason));
  }
  if (!support.IsSupported(entry.format)) {
    return Fail(ReplacementStatus::kUnsupportedFormat,
                std::format("the device cannot sample and filter {}", GetFormatName(entry.format)));
  }
  if (entry.width > limits.max_dimension || entry.height > limits.max_dimension) {
    return Fail(ReplacementStatus::kTooLarge, std::format("{}x{} exceeds the {} limit", entry.width,
                                                          entry.height, limits.max_dimension));
  }
  if (entry.array_size > limits.max_array_layers) {
    return Fail(
        ReplacementStatus::kTooLarge,
        std::format("{} layers exceed the {} limit", entry.array_size, limits.max_array_layers));
  }
  u64 size = GetEntryImageSize(entry);
  if (memory_used_bytes + size > limits.memory_budget_bytes) {
    return Fail(ReplacementStatus::kMemoryLimit,
                std::format("{} KB would exceed the {} MB budget, {} KB in use", size >> 10,
                            limits.memory_budget_bytes >> 20, memory_used_bytes >> 10));
  }
  return {};
}

std::expected<ReplacementPack, std::string> ReplacementPack::Load(
    const std::filesystem::path& directory, std::vector<std::string>* warnings) {
  auto text = ReadWholeFile(directory / kPackManifestName);
  if (!text) {
    return std::unexpected(text.error());
  }
  auto manifest = ParsePackManifest(
      std::string_view(reinterpret_cast<const char*>(text->data()), text->size()), warnings);
  if (!manifest) {
    return std::unexpected(std::format("{}: {}", kPackManifestName, manifest.error()));
  }
  ReplacementPack pack;
  pack.directory_ = directory;
  pack.name_ = manifest->name;
  for (PackEntry& entry : manifest->entries) {
    u64 id = entry.id;
    if (!pack.entries_.emplace(id, std::move(entry)).second && warnings) {
      warnings->push_back(
          std::format("duplicate id {}, the first entry stays", FormatTextureId(id)));
    }
  }
  return pack;
}

const PackEntry* ReplacementPack::Find(u64 id) const {
  auto it = entries_.find(id);
  return it != entries_.end() ? &it->second : nullptr;
}

std::expected<DdsImage, ReplacementError> ReplacementPack::LoadImage(const PackEntry& entry) const {
  auto data = ReadWholeFile(directory_ / entry.file);
  if (!data) {
    return Fail(ReplacementStatus::kCorruptData, data.error());
  }
  if (data->size() != entry.data_size) {
    return Fail(ReplacementStatus::kCorruptData,
                std::format("{} is {} bytes, the manifest records {}", entry.file, data->size(),
                            entry.data_size));
  }
  if (HashBytes(*data) != entry.data_hash) {
    return Fail(ReplacementStatus::kCorruptData,
                std::format("{} does not match the manifest hash", entry.file));
  }
  auto image = ParseDds(*data);
  if (!image) {
    return Fail(ReplacementStatus::kCorruptData, std::format("{}: {}", entry.file, image.error()));
  }
  if (image->format != entry.format || image->width != entry.width ||
      image->height != entry.height || image->mip_count != entry.mip_levels ||
      image->array_size != entry.array_size || image->is_cube != entry.cube) {
    return Fail(ReplacementStatus::kCorruptData,
                std::format("{} is {} {}x{} with {} levels and {} layers, the manifest differs",
                            entry.file, GetFormatName(image->format), image->width, image->height,
                            image->mip_count, image->array_size));
  }
  return std::move(*image);
}

}  // namespace rex::gpu::custom_texture
