/**
 * @file        gpu/xenos/custom_texture/pack_builder.cpp
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "gpu/xenos/custom_texture/pack_builder.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstring>
#include <format>

#include <toml++/toml.hpp>

#include "gpu/xenos/custom_texture/bc_codec.h"
#include "gpu/xenos/custom_texture/dumper.h"
#include "gpu/xenos/custom_texture/file_io.h"
#include "gpu/xenos/custom_texture/pack.h"

// Private copy of stb_image, static so it cannot clash with another one in the same binary.
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#endif
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_GIF
#define STBI_NO_PSD
#define STBI_NO_PIC
#define STBI_NO_PNM
#include <stb_image.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace rex::gpu::custom_texture {

namespace {

std::string ToLower(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return text;
}

constexpr std::string_view kSourceExtensions[] = {".dds", ".png",  ".tga", ".hdr",
                                                  ".jpg", ".jpeg", ".bmp"};

std::expected<void, std::string> CheckAspect(const DumpManifest& dump, u32 width, u32 height) {
  if (!width || !height) {
    return std::unexpected("empty image");
  }
  if (width > 16384 || height > 16384) {
    return std::unexpected(std::format("{}x{} exceeds 16384", width, height));
  }
  if (static_cast<u64>(width) * dump.height != static_cast<u64>(height) * dump.width) {
    return std::unexpected(
        std::format("{}x{} per layer does not keep the {}x{} aspect ratio of "
                    "the original",
                    width, height, dump.width, dump.height));
  }
  if (dump.cube && width != height) {
    return std::unexpected("cube faces must be square");
  }
  return {};
}

std::expected<void, std::string> CheckFormat(Format format, u32 guest_format) {
  if (std::string_view reason = CheckFormatCompatibility(format, guest_format); !reason.empty()) {
    return std::unexpected(std::format("{} cannot replace {}: {}", GetFormatName(format),
                                       GetGuestFormatName(guest_format), reason));
  }
  return {};
}

/** Decodes one uncompressed DDS level to RGBA8 or RGBA float. */
void DecodeUncompressedLevel(const DdsImage& dds, u32 layer, u32 mip, std::vector<u8>& rgba8,
                             std::vector<float>& rgba_float) {
  u32 width = std::max(dds.width >> mip, 1u), height = std::max(dds.height >> mip, 1u);
  std::span<const u8> data(dds.data.data() + dds.GetSubresourceOffset(layer, mip),
                           static_cast<size_t>(dds.GetSubresourceSize(mip)));
  if (dds.format == Format::kR16G16B16A16Float) {
    size_t count = static_cast<size_t>(width) * height * 4;
    for (size_t i = 0; i < count; ++i) {
      rgba_float.push_back(HalfToFloat(static_cast<u16>(data[i * 2] | (data[i * 2 + 1] << 8))));
    }
  } else if (auto decoded = DecodeLevelToRgba8(dds.format, width, height, data)) {
    rgba8.insert(rgba8.end(), decoded->begin(), decoded->end());
  }
}

}  // namespace

std::optional<MipMode> ParseMipMode(std::string_view name) {
  if (name == "generate")
    return MipMode::kGenerate;
  if (name == "keep")
    return MipMode::kKeep;
  if (name == "none")
    return MipMode::kNone;
  return std::nullopt;
}

const char* GetMipModeName(MipMode mode) {
  switch (mode) {
    case MipMode::kGenerate:
      return "generate";
    case MipMode::kKeep:
      return "keep";
    case MipMode::kNone:
      return "none";
  }
  return "unknown";
}

std::expected<BuildProfile, std::string> ParseBuildProfile(std::string_view text) {
  toml::table root;
  try {
    root = toml::parse(text);
  } catch (const toml::parse_error& error) {
    return std::unexpected(std::format("TOML error: {}", error.description()));
  }
  BuildProfile profile;
  auto read_settings = [](const toml::table& table,
                          BuildProfile::Rule& rule) -> std::expected<void, std::string> {
    if (auto format = table["format"].value<std::string>()) {
      if (ToLower(*format) == "auto") {
        rule.format_auto = true;
      } else if (auto parsed = ParseFormat(*format); parsed && IsPackFormat(*parsed)) {
        rule.format = parsed;
      } else {
        return std::unexpected(std::format("format '{}' is not auto or BC1 to BC7", *format));
      }
    }
    if (auto mips = table["mips"].value<std::string>()) {
      rule.mips = ParseMipMode(*mips);
      if (!rule.mips) {
        return std::unexpected(std::format("mips '{}' is not generate, keep or none", *mips));
      }
    }
    if (auto filter = table["mip_filter"].value<std::string>()) {
      rule.mip_filter = ParseMipFilter(*filter);
      if (!rule.mip_filter) {
        return std::unexpected(
            std::format("mip_filter '{}' is not color, linear or normal", *filter));
      }
    }
    return {};
  };
  if (const toml::table* defaults = root["default"].as_table()) {
    BuildProfile::Rule rule;
    if (auto read = read_settings(*defaults, rule); !read) {
      return std::unexpected(std::format("[default]: {}", read.error()));
    }
    profile.defaults.format = rule.format;
    profile.defaults.mips = rule.mips.value_or(profile.defaults.mips);
    profile.defaults.mip_filter = rule.mip_filter.value_or(profile.defaults.mip_filter);
  }
  if (const toml::array* rules = root["rule"].as_array()) {
    size_t index = 0;
    for (const toml::node& node : *rules) {
      const toml::table* table = node.as_table();
      if (!table) {
        return std::unexpected(std::format("rule #{} is not a table", index));
      }
      BuildProfile::Rule rule;
      if (auto id = (*table)["id"].value<std::string>()) {
        rule.id = ParseTextureId(*id);
        if (!rule.id) {
          return std::unexpected(std::format("rule #{}: id '{}' is not 16 hex digits", index, *id));
        }
      }
      if (auto guest = (*table)["guest_format"].value<std::string>()) {
        rule.guest_format = ParseGuestFormatName(*guest);
        if (!rule.guest_format) {
          return std::unexpected(std::format("rule #{}: unknown guest_format '{}'", index, *guest));
        }
      }
      if (!rule.id && !rule.guest_format) {
        return std::unexpected(
            std::format("rule #{} matches nothing, set id or guest_format", index));
      }
      if (auto read = read_settings(*table, rule); !read) {
        return std::unexpected(std::format("rule #{}: {}", index, read.error()));
      }
      profile.rules.push_back(rule);
      ++index;
    }
  }
  return profile;
}

BuildSettings ResolveBuildSettings(const BuildProfile& profile, const DumpManifest& dump) {
  BuildSettings settings = profile.defaults;
  for (const BuildProfile::Rule& rule : profile.rules) {
    if ((rule.id && *rule.id != dump.id) ||
        (rule.guest_format && *rule.guest_format != dump.guest.format)) {
      continue;
    }
    if (rule.format_auto) {
      settings.format.reset();
    } else if (rule.format) {
      settings.format = rule.format;
    }
    settings.mips = rule.mips.value_or(settings.mips);
    settings.mip_filter = rule.mip_filter.value_or(settings.mip_filter);
    break;
  }
  return settings;
}

Format ChooseDefaultFormat(u32 guest_format) {
  if (IsGuestFormatFloat(guest_format)) {
    return Format::kBC6H;
  }
  u8 channels = GetGuestChannels(guest_format);
  if (channels == kChannelR) {
    return Format::kBC4;
  }
  if (channels == (kChannelR | kChannelG)) {
    return Format::kBC5;
  }
  return Format::kBC7;
}

std::expected<SourceImage, std::string> LoadSourceImage(const std::filesystem::path& path) {
  auto file = ReadWholeFile(path);
  if (!file) {
    return std::unexpected(file.error());
  }
  SourceImage source;
  std::string extension = ToLower(path.extension().string());
  if (extension == ".dds") {
    auto dds = ParseDds(*file);
    if (!dds) {
      return std::unexpected(dds.error());
    }
    source.width = dds->width;
    source.height = dds->height * dds->array_size;
    source.description = std::format("DDS {}", GetFormatName(dds->format));
    const FormatInfo& info = GetFormatInfo(dds->format);
    source.channels = static_cast<u32>(std::popcount(info.channels));
    if (!info.compressed) {
      source.hdr = dds->format == Format::kR16G16B16A16Float;
      for (u32 layer = 0; layer < dds->array_size; ++layer) {
        DecodeUncompressedLevel(*dds, layer, 0, source.rgba8, source.rgba_float);
      }
    }
    source.dds = std::move(*dds);
    return source;
  }
  int width = 0, height = 0, components = 0;
  auto* data = reinterpret_cast<const stbi_uc*>(file->data());
  int size = static_cast<int>(file->size());
  if (!stbi_info_from_memory(data, size, &width, &height, &components)) {
    return std::unexpected(std::format("cannot decode the image: {}", stbi_failure_reason()));
  }
  source.width = static_cast<u32>(width);
  source.height = static_cast<u32>(height);
  source.channels = static_cast<u32>(components);
  if (stbi_is_hdr_from_memory(data, size)) {
    float* pixels = stbi_loadf_from_memory(data, size, &width, &height, &components, 4);
    if (!pixels) {
      return std::unexpected(std::format("cannot decode the image: {}", stbi_failure_reason()));
    }
    source.hdr = true;
    source.rgba_float.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
    stbi_image_free(pixels);
    source.description = std::format("{} float, {} components", extension, source.channels);
  } else {
    stbi_uc* pixels = stbi_load_from_memory(data, size, &width, &height, &components, 4);
    if (!pixels) {
      return std::unexpected(std::format("cannot decode the image: {}", stbi_failure_reason()));
    }
    source.rgba8.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
    stbi_image_free(pixels);
    source.description = std::format("{} 8 bit, {} components", extension, source.channels);
  }
  return source;
}

std::expected<DdsImage, std::string> BuildReplacementImage(const DumpManifest& dump,
                                                           const DdsImage* original,
                                                           const SourceImage& source,
                                                           const BuildSettings& settings) {
  u32 layers = dump.array_size;
  u32 guest_format = dump.guest.format;

  // Block compressed sources pass through unchanged: they are never decoded and re-encoded.
  if (source.dds && GetFormatInfo(source.dds->format).compressed) {
    const DdsImage& in = *source.dds;
    Format format = settings.format.value_or(in.format);
    if (format != in.format) {
      return std::unexpected(std::format(
          "the source is already {} and the profile asks for {}, pre-encoded data is never "
          "re-encoded, provide an uncompressed source or set format = \"auto\"",
          GetFormatName(in.format), GetFormatName(format)));
    }
    if (in.array_size != layers || in.is_cube != dump.cube) {
      return std::unexpected(std::format("the source has {} layers{}, the original {}{}",
                                         in.array_size, in.is_cube ? " (cube)" : "", layers,
                                         dump.cube ? " (cube)" : ""));
    }
    if (auto ok = CheckAspect(dump, in.width, in.height); !ok) {
      return std::unexpected(ok.error());
    }
    if (auto ok = CheckFormat(format, guest_format); !ok) {
      return std::unexpected(ok.error());
    }
    u32 full = GetFullMipCount(in.width, in.height);
    if (settings.mips == MipMode::kGenerate && in.mip_count < full) {
      return std::unexpected(std::format(
          "the source has {} of {} levels and generating the rest would re-encode it, include "
          "every level, or use mips = \"keep\" or \"none\"",
          in.mip_count, full));
    }
    if (settings.mips != MipMode::kNone) {
      return in;
    }
    DdsImage out = in;
    out.mip_count = 1;
    out.data.clear();
    for (u32 layer = 0; layer < in.array_size; ++layer) {
      auto begin = in.data.begin() + static_cast<std::ptrdiff_t>(in.GetSubresourceOffset(layer, 0));
      out.data.insert(out.data.end(), begin,
                      begin + static_cast<std::ptrdiff_t>(in.GetSubresourceSize(0)));
    }
    return out;
  }

  if (source.height % layers) {
    return std::unexpected(
        std::format("height {} is not a multiple of the {} stacked layers", source.height, layers));
  }
  u32 width = source.width, height = source.height / layers;
  if (auto ok = CheckAspect(dump, width, height); !ok) {
    return std::unexpected(ok.error());
  }
  Format format = settings.format.value_or(ChooseDefaultFormat(guest_format));
  if (auto ok = CheckFormat(format, guest_format); !ok) {
    return std::unexpected(ok.error());
  }
  bool hdr_format = GetFormatInfo(format).hdr;

  // Bring the pixels to the precision the encoder reads, refusing lossy conversions.
  std::vector<u8> rgba8 = source.rgba8;
  std::vector<float> rgba_float = source.rgba_float;
  if (source.hdr && !hdr_format) {
    for (size_t i = 0; i < rgba_float.size(); ++i) {
      if (rgba_float[i] > 1.0f + 1e-4f || rgba_float[i] < 0.0f) {
        return std::unexpected(std::format(
            "the source holds values outside 0 to 1, which {} cannot store, use BC6H for "
            "floating point textures",
            GetFormatName(format)));
      }
    }
    rgba8.resize(rgba_float.size());
    for (size_t i = 0; i < rgba_float.size(); ++i) {
      rgba8[i] = static_cast<u8>(std::lround(std::clamp(rgba_float[i], 0.0f, 1.0f) * 255.0f));
    }
  } else if (!source.hdr && hdr_format) {
    rgba_float.resize(rgba8.size());
    for (size_t i = 0; i < rgba8.size(); ++i) {
      rgba_float[i] = rgba8[i] / 255.0f;
    }
  }

  // Alpha checks.
  bool source_has_alpha = source.channels == 2 || source.channels == 4;
  bool source_alpha_partial = false, source_alpha_used = false;
  size_t texel_count = static_cast<size_t>(width) * height * layers;
  for (size_t i = 0; i < texel_count; ++i) {
    float alpha = hdr_format ? rgba_float[i * 4 + 3] : rgba8[i * 4 + 3] / 255.0f;
    source_alpha_used |= alpha < 1.0f;
    source_alpha_partial |= alpha > 0.0f && alpha < 1.0f;
  }
  if (original && !source_has_alpha && (GetFormatInfo(format).channels & kChannelA)) {
    bool original_alpha_used = false;
    for (u32 layer = 0; layer < original->array_size && !original_alpha_used; ++layer) {
      auto decoded = DecodeLevelToRgba8(
          original->format, original->width, original->height,
          std::span<const u8>(original->data)
              .subspan(static_cast<size_t>(original->GetSubresourceOffset(layer, 0)),
                       static_cast<size_t>(original->GetSubresourceSize(0))));
      if (decoded) {
        for (size_t i = 3; i < decoded->size(); i += 4) {
          original_alpha_used |= (*decoded)[i] != 255;
        }
      }
    }
    if (original_alpha_used) {
      return std::unexpected(
          "the original uses alpha and the source has no alpha channel, keep the alpha channel "
          "when editing or upscaling");
    }
  }
  if (format == Format::kBC6H && source_alpha_used) {
    return std::unexpected("BC6H has no alpha and the source uses it");
  }
  if (format == Format::kBC1 && source_alpha_partial) {
    return std::unexpected(
        "BC1 keeps 1 bit alpha and the source has partial alpha, use BC2, BC3 or BC7");
  }

  u32 full = GetFullMipCount(width, height);
  u32 level_count = 1;
  bool keep_source_levels = false;
  if (settings.mips == MipMode::kGenerate) {
    level_count = full;
  } else if (settings.mips == MipMode::kKeep && source.dds) {
    level_count = source.dds->mip_count;
    keep_source_levels = level_count > 1;
  }

  DdsImage out;
  out.format = format;
  out.width = width;
  out.height = height;
  out.mip_count = level_count;
  out.array_size = layers;
  out.is_cube = dump.cube;
  size_t layer_texels = static_cast<size_t>(width) * height * 4;
  for (u32 layer = 0; layer < layers; ++layer) {
    for (u32 mip = 0; mip < level_count; ++mip) {
      u32 level_width = std::max(width >> mip, 1u), level_height = std::max(height >> mip, 1u);
      std::vector<u8> level8;
      std::vector<float> levelf;
      if (mip == 0) {
        if (hdr_format) {
          levelf.assign(
              rgba_float.begin() + static_cast<std::ptrdiff_t>(layer * layer_texels),
              rgba_float.begin() + static_cast<std::ptrdiff_t>((layer + 1) * layer_texels));
        } else {
          level8.assign(rgba8.begin() + static_cast<std::ptrdiff_t>(layer * layer_texels),
                        rgba8.begin() + static_cast<std::ptrdiff_t>((layer + 1) * layer_texels));
        }
      } else if (keep_source_levels) {
        DecodeUncompressedLevel(*source.dds, layer, mip, level8, levelf);
        if (hdr_format && levelf.empty()) {
          for (u8 value : level8) {
            levelf.push_back(value / 255.0f);
          }
        } else if (!hdr_format && level8.empty()) {
          for (float value : levelf) {
            level8.push_back(static_cast<u8>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f)));
          }
        }
      }
      if (mip != 0 && !keep_source_levels) {
        continue;  // Generated below for the whole chain at once.
      }
      auto encoded = EncodeLevel(format, level_width, level_height, level8, levelf);
      if (!encoded) {
        return std::unexpected(encoded.error());
      }
      out.data.insert(out.data.end(), encoded->begin(), encoded->end());
    }
    if (settings.mips == MipMode::kGenerate && level_count > 1) {
      if (hdr_format) {
        std::span<const float> base(rgba_float.data() + layer * layer_texels, layer_texels);
        auto levels = GenerateMips(width, height, base, level_count, settings.mip_filter);
        for (size_t mip = 1; mip < levels.size(); ++mip) {
          auto encoded =
              EncodeLevel(format, levels[mip].width, levels[mip].height, {}, levels[mip].rgba);
          if (!encoded) {
            return std::unexpected(encoded.error());
          }
          out.data.insert(out.data.end(), encoded->begin(), encoded->end());
        }
      } else {
        std::span<const u8> base(rgba8.data() + layer * layer_texels, layer_texels);
        auto levels = GenerateMips(width, height, base, level_count, settings.mip_filter);
        for (size_t mip = 1; mip < levels.size(); ++mip) {
          auto encoded =
              EncodeLevel(format, levels[mip].width, levels[mip].height, levels[mip].rgba, {});
          if (!encoded) {
            return std::unexpected(encoded.error());
          }
          out.data.insert(out.data.end(), encoded->begin(), encoded->end());
        }
      }
    }
  }
  if (out.data.size() != out.GetExpectedDataSize()) {
    return std::unexpected("internal error: encoded size mismatch");
  }
  return out;
}

std::expected<BuildReport, std::string> BuildPack(const BuildOptions& options) {
  std::error_code error;
  if (!std::filesystem::is_directory(options.dump_directory, error)) {
    return std::unexpected(std::format("{} is not a folder", options.dump_directory.string()));
  }
  if (!std::filesystem::is_directory(options.input_directory, error)) {
    return std::unexpected(std::format("{} is not a folder", options.input_directory.string()));
  }
  std::filesystem::path textures_directory = options.output_directory / "textures";
  std::filesystem::create_directories(textures_directory, error);
  if (error) {
    return std::unexpected(
        std::format("cannot create {}: {}", textures_directory.string(), error.message()));
  }
  RemoveStaleTempFiles(options.output_directory);
  RemoveStaleTempFiles(textures_directory);

  std::vector<std::filesystem::path> manifests;
  for (std::filesystem::directory_iterator it(options.dump_directory, error), end;
       !error && it != end; it.increment(error)) {
    if (it->path().extension() == ".toml" && ParseTextureId(it->path().stem().string())) {
      manifests.push_back(it->path());
    }
  }
  std::sort(manifests.begin(), manifests.end());

  BuildReport report;
  report.manifest.name = options.name;
  for (const std::filesystem::path& manifest_path : manifests) {
    u64 id = *ParseTextureId(manifest_path.stem().string());
    std::string stem = FormatTextureId(id);
    BuildItem item;
    item.id = id;
    item.file = manifest_path.filename().string();
    auto fail = [&](std::string file, std::string message) {
      item.result = BuildItem::Result::kFailed;
      item.file = std::move(file);
      item.message = std::move(message);
      ++report.failed;
      report.items.push_back(item);
    };

    std::filesystem::path source_path;
    for (std::string_view extension : kSourceExtensions) {
      std::filesystem::path candidate = options.input_directory / (stem + std::string(extension));
      if (std::filesystem::is_regular_file(candidate, error)) {
        source_path = candidate;
        break;
      }
    }
    if (source_path.empty()) {
      item.result = BuildItem::Result::kNoSource;
      ++report.no_source;
      report.items.push_back(item);
      continue;
    }

    auto dump = TextureDumper::ValidateDump(options.dump_directory, id, options.verify_dump_hashes);
    if (!dump) {
      fail(manifest_path.filename().string(),
           std::format("incomplete or invalid dump: {}", dump.error()));
      continue;
    }
    std::optional<DdsImage> original;
    if (auto original_file = ReadWholeFile(options.dump_directory / dump->file)) {
      if (auto parsed = ParseDds(*original_file)) {
        original = std::move(*parsed);
      }
    }
    auto source = LoadSourceImage(source_path);
    if (!source) {
      fail(source_path.filename().string(), source.error());
      continue;
    }
    BuildSettings settings = ResolveBuildSettings(options.profile, *dump);
    auto image = BuildReplacementImage(*dump, original ? &*original : nullptr, *source, settings);
    if (!image) {
      fail(source_path.filename().string(), image.error());
      continue;
    }
    auto dds = WriteDds(*image);
    if (!dds) {
      fail(source_path.filename().string(), dds.error());
      continue;
    }
    std::string relative = "textures/" + stem + ".dds";
    if (auto written = WriteFileAtomic(options.output_directory / relative, *dds); !written) {
      fail(relative, written.error());
      continue;
    }
    PackEntry entry;
    entry.id = id;
    entry.file = relative;
    entry.format = image->format;
    entry.width = image->width;
    entry.height = image->height;
    entry.mip_levels = image->mip_count;
    entry.array_size = image->array_size;
    entry.cube = image->is_cube;
    entry.data_size = dds->size();
    entry.data_hash = HashBytes(*dds);
    entry.source_file = source_path.filename().string();
    entry.source_format = source->description;
    entry.guest_format = dump->guest.format;
    entry.guest_dimension = dump->guest.dimension;
    entry.guest_width = dump->guest.width;
    entry.guest_height = dump->guest.height;
    entry.guest_array_size = dump->guest.depth_or_array_size;
    report.manifest.entries.push_back(std::move(entry));
    item.result = BuildItem::Result::kBuilt;
    item.file = relative;
    item.message = std::format("{} {}x{}, {} levels, {} mip filter", GetFormatName(image->format),
                               image->width, image->height, image->mip_count,
                               GetMipFilterName(settings.mip_filter));
    ++report.built;
    report.items.push_back(item);
  }

  std::string manifest_text = SerializePackManifest(report.manifest);
  if (auto written = WriteFileAtomic(options.output_directory / kPackManifestName, manifest_text);
      !written) {
    return std::unexpected(written.error());
  }
  return report;
}

std::expected<std::vector<PackCheck>, std::string> VerifyPack(
    const std::filesystem::path& directory, std::vector<std::string>* warnings) {
  auto pack = ReplacementPack::Load(directory, warnings);
  if (!pack) {
    return std::unexpected(pack.error());
  }
  FormatSupport all_formats;
  all_formats.supported.fill(true);
  ReplacementLimits no_limits;
  no_limits.max_dimension = 16384;
  no_limits.max_array_layers = 2048;
  no_limits.memory_budget_bytes = ~u64(0) >> 1;
  std::vector<PackCheck> checks;
  for (const auto& [id, entry] : pack->entries()) {
    PackCheck check{id, entry.file, {}};
    GuestTextureDesc guest;
    guest.format = entry.guest_format;
    guest.dimension = entry.guest_dimension;
    guest.width = entry.guest_width;
    guest.height = entry.guest_height;
    guest.depth_or_array_size = entry.guest_array_size;
    if (auto valid = ValidateEntry(entry, guest, all_formats, no_limits, 0); !valid) {
      check.error = std::format("{}: {}", GetReplacementStatusName(valid.error().status),
                                valid.error().reason);
    } else if (auto image = pack->LoadImage(entry); !image) {
      check.error = std::format("{}: {}", GetReplacementStatusName(image.error().status),
                                image.error().reason);
    }
    checks.push_back(std::move(check));
  }
  std::sort(checks.begin(), checks.end(),
            [](const PackCheck& a, const PackCheck& b) { return a.id < b.id; });
  return checks;
}

}  // namespace rex::gpu::custom_texture
