/**
 * @file        gpu/xenos/custom_texture/manifest.cpp
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "gpu/xenos/custom_texture/manifest.h"

#include <filesystem>

#include <format>
#include <sstream>

#include <toml++/toml.hpp>

namespace rex::gpu::custom_texture {

namespace {

template <typename T>
std::expected<T, std::string> Get(const toml::table& table, std::string_view key) {
  auto value = table[key].value<T>();
  if (!value) {
    return std::unexpected(std::format("missing or invalid '{}'", key));
  }
  return *value;
}

std::expected<u32, std::string> GetU32(const toml::table& table, std::string_view key,
                                       u32 max = UINT32_MAX) {
  auto value = Get<i64>(table, key);
  if (!value) {
    return std::unexpected(value.error());
  }
  if (*value < 0 || static_cast<u64>(*value) > max) {
    return std::unexpected(std::format("'{}' is out of range", key));
  }
  return static_cast<u32>(*value);
}

std::expected<u64, std::string> GetId(const toml::table& table, std::string_view key) {
  auto text = Get<std::string>(table, key);
  if (!text) {
    return std::unexpected(text.error());
  }
  auto id = ParseTextureId(*text);
  if (!id) {
    return std::unexpected(std::format("'{}' is not 16 hex digits", key));
  }
  return *id;
}

std::expected<Format, std::string> GetFormat(const toml::table& table, std::string_view key) {
  auto text = Get<std::string>(table, key);
  if (!text) {
    return std::unexpected(text.error());
  }
  auto format = ParseFormat(*text);
  if (!format) {
    return std::unexpected(std::format("unknown format '{}'", *text));
  }
  return *format;
}

std::expected<u32, std::string> GetGuestFormat(const toml::table& table, std::string_view key) {
  auto text = Get<std::string>(table, key);
  if (!text) {
    return std::unexpected(text.error());
  }
  auto format = ParseGuestFormatName(*text);
  if (!format) {
    return std::unexpected(std::format("unknown guest format '{}'", *text));
  }
  return *format;
}

std::expected<u32, std::string> GetDimension(const toml::table& table, std::string_view key) {
  auto text = Get<std::string>(table, key);
  if (!text) {
    return std::unexpected(text.error());
  }
  auto dimension = ParseDimensionName(*text);
  if (!dimension) {
    return std::unexpected(std::format("unknown dimension '{}'", *text));
  }
  return *dimension;
}

std::string ToText(const toml::table& table) {
  std::ostringstream stream;
  stream << table << '\n';
  return stream.str();
}

#define REX_MANIFEST_TRY(target, expression)              \
  {                                                       \
    auto rex_manifest_value = (expression);               \
    if (!rex_manifest_value) {                            \
      return std::unexpected(rex_manifest_value.error()); \
    }                                                     \
    target = *rex_manifest_value;                         \
  }

std::expected<PackEntry, std::string> ParsePackEntry(const toml::table& table) {
  PackEntry entry;
  REX_MANIFEST_TRY(entry.id, GetId(table, "id"));
  REX_MANIFEST_TRY(entry.file, Get<std::string>(table, "file"));
  REX_MANIFEST_TRY(entry.format, GetFormat(table, "format"));
  REX_MANIFEST_TRY(entry.width, GetU32(table, "width"));
  REX_MANIFEST_TRY(entry.height, GetU32(table, "height"));
  REX_MANIFEST_TRY(entry.mip_levels, GetU32(table, "mip_levels"));
  REX_MANIFEST_TRY(entry.array_size, GetU32(table, "array_size"));
  REX_MANIFEST_TRY(entry.cube, Get<bool>(table, "cube"));
  i64 data_size = 0;
  REX_MANIFEST_TRY(data_size, Get<i64>(table, "data_size"));
  if (data_size <= 0) {
    return std::unexpected("'data_size' is out of range");
  }
  entry.data_size = static_cast<u64>(data_size);
  REX_MANIFEST_TRY(entry.data_hash, Get<std::string>(table, "data_hash"));
  entry.source_file = table["source_file"].value_or(std::string());
  entry.source_format = table["source_format"].value_or(std::string());
  REX_MANIFEST_TRY(entry.guest_format, GetGuestFormat(table, "guest_format"));
  REX_MANIFEST_TRY(entry.guest_dimension, GetDimension(table, "guest_dimension"));
  REX_MANIFEST_TRY(entry.guest_width, GetU32(table, "guest_width"));
  REX_MANIFEST_TRY(entry.guest_height, GetU32(table, "guest_height"));
  REX_MANIFEST_TRY(entry.guest_array_size, GetU32(table, "guest_array_size"));
  if (entry.file.empty() || entry.file.find("..") != std::string::npos ||
      entry.file.front() == '/' || entry.file.front() == '\\' ||
      entry.file.find(':') != std::string::npos ||
      std::filesystem::path(entry.file).has_root_path()) {
    return std::unexpected("'file' must be a relative path inside the pack");
  }
  return entry;
}

}  // namespace

std::string SerializeDumpManifest(const DumpManifest& m) {
  toml::table texture{
      {"id", FormatTextureId(m.id)},
      {"id_version", static_cast<i64>(kTextureIdVersion)},
      {"guest_format", GetGuestFormatName(m.guest.format)},
      {"dimension", GetDimensionName(m.guest.dimension)},
      {"width", static_cast<i64>(m.guest.width)},
      {"height", static_cast<i64>(m.guest.height)},
      {"array_size", static_cast<i64>(m.guest.depth_or_array_size)},
      {"guest_mip_levels", static_cast<i64>(m.guest.mip_max_level + 1)},
      {"pitch", static_cast<i64>(m.guest.pitch)},
      {"endianness", static_cast<i64>(m.guest.endianness)},
      {"tiled", m.guest.tiled},
      {"packed_mips", m.guest.packed_mips},
  };
  toml::table dump{
      {"format", GetFormatName(m.format)},
      {"file", m.file},
      {"width", static_cast<i64>(m.width)},
      {"height", static_cast<i64>(m.height)},
      {"array_size", static_cast<i64>(m.array_size)},
      {"mip_levels", static_cast<i64>(m.mip_levels)},
      {"cube", m.cube},
      {"data_size", static_cast<i64>(m.data_size)},
      {"data_hash", m.data_hash},
  };
  if (!m.preview.empty()) {
    dump.insert("preview", m.preview);
  }
  toml::table root{
      {"version", static_cast<i64>(kDumpManifestVersion)},
      {"texture", std::move(texture)},
      {"dump", std::move(dump)},
  };
  return ToText(root);
}

std::expected<DumpManifest, std::string> ParseDumpManifest(std::string_view text) {
  toml::table root;
  try {
    root = toml::parse(text);
  } catch (const toml::parse_error& error) {
    return std::unexpected(std::format("TOML error: {}", error.description()));
  }
  u32 version = 0;
  REX_MANIFEST_TRY(version, GetU32(root, "version"));
  if (version != kDumpManifestVersion) {
    return std::unexpected(std::format("unsupported dump manifest version {}", version));
  }
  const toml::table* texture = root["texture"].as_table();
  const toml::table* dump = root["dump"].as_table();
  if (!texture || !dump) {
    return std::unexpected("missing [texture] or [dump]");
  }
  u32 id_version = 0;
  REX_MANIFEST_TRY(id_version, GetU32(*texture, "id_version"));
  if (id_version != kTextureIdVersion) {
    return std::unexpected(
        std::format("id version {} does not match {}", id_version, kTextureIdVersion));
  }
  DumpManifest m;
  REX_MANIFEST_TRY(m.id, GetId(*texture, "id"));
  REX_MANIFEST_TRY(m.guest.format, GetGuestFormat(*texture, "guest_format"));
  REX_MANIFEST_TRY(m.guest.dimension, GetDimension(*texture, "dimension"));
  REX_MANIFEST_TRY(m.guest.width, GetU32(*texture, "width"));
  REX_MANIFEST_TRY(m.guest.height, GetU32(*texture, "height"));
  REX_MANIFEST_TRY(m.guest.depth_or_array_size, GetU32(*texture, "array_size"));
  u32 guest_mip_levels = 1;
  REX_MANIFEST_TRY(guest_mip_levels, GetU32(*texture, "guest_mip_levels", 16));
  if (guest_mip_levels == 0) {
    return std::unexpected("'guest_mip_levels' is out of range");
  }
  m.guest.mip_max_level = guest_mip_levels - 1;
  REX_MANIFEST_TRY(m.guest.pitch, GetU32(*texture, "pitch"));
  REX_MANIFEST_TRY(m.guest.endianness, GetU32(*texture, "endianness", 3));
  REX_MANIFEST_TRY(m.guest.tiled, Get<bool>(*texture, "tiled"));
  REX_MANIFEST_TRY(m.guest.packed_mips, Get<bool>(*texture, "packed_mips"));
  REX_MANIFEST_TRY(m.format, GetFormat(*dump, "format"));
  REX_MANIFEST_TRY(m.file, Get<std::string>(*dump, "file"));
  m.preview = (*dump)["preview"].value_or(std::string());
  REX_MANIFEST_TRY(m.width, GetU32(*dump, "width"));
  REX_MANIFEST_TRY(m.height, GetU32(*dump, "height"));
  REX_MANIFEST_TRY(m.array_size, GetU32(*dump, "array_size"));
  REX_MANIFEST_TRY(m.mip_levels, GetU32(*dump, "mip_levels"));
  REX_MANIFEST_TRY(m.cube, Get<bool>(*dump, "cube"));
  i64 data_size = 0;
  REX_MANIFEST_TRY(data_size, Get<i64>(*dump, "data_size"));
  if (data_size <= 0) {
    return std::unexpected("'data_size' is out of range");
  }
  m.data_size = static_cast<u64>(data_size);
  REX_MANIFEST_TRY(m.data_hash, Get<std::string>(*dump, "data_hash"));
  if (m.file.empty() || m.file.find_first_of("/\\") != std::string::npos) {
    return std::unexpected("'file' must be a file name next to the manifest");
  }
  return m;
}

std::string SerializePackManifest(const PackManifest& manifest) {
  toml::array textures;
  for (const PackEntry& e : manifest.entries) {
    textures.push_back(toml::table{
        {"id", FormatTextureId(e.id)},
        {"file", e.file},
        {"format", GetFormatName(e.format)},
        {"width", static_cast<i64>(e.width)},
        {"height", static_cast<i64>(e.height)},
        {"mip_levels", static_cast<i64>(e.mip_levels)},
        {"array_size", static_cast<i64>(e.array_size)},
        {"cube", e.cube},
        {"data_size", static_cast<i64>(e.data_size)},
        {"data_hash", e.data_hash},
        {"source_file", e.source_file},
        {"source_format", e.source_format},
        {"guest_format", GetGuestFormatName(e.guest_format)},
        {"guest_dimension", GetDimensionName(e.guest_dimension)},
        {"guest_width", static_cast<i64>(e.guest_width)},
        {"guest_height", static_cast<i64>(e.guest_height)},
        {"guest_array_size", static_cast<i64>(e.guest_array_size)},
    });
  }
  toml::table root{
      {"pack", toml::table{{"version", static_cast<i64>(manifest.version)},
                           {"name", manifest.name},
                           {"id_version", static_cast<i64>(kTextureIdVersion)}}},
      {"texture", std::move(textures)},
  };
  return ToText(root);
}

std::expected<PackManifest, std::string> ParsePackManifest(std::string_view text,
                                                           std::vector<std::string>* entry_errors) {
  toml::table root;
  try {
    root = toml::parse(text);
  } catch (const toml::parse_error& error) {
    return std::unexpected(std::format("TOML error: {}", error.description()));
  }
  const toml::table* pack = root["pack"].as_table();
  if (!pack) {
    return std::unexpected("missing [pack]");
  }
  PackManifest manifest;
  REX_MANIFEST_TRY(manifest.version, GetU32(*pack, "version"));
  if (manifest.version != kPackManifestVersion) {
    return std::unexpected(std::format("unsupported pack version {}", manifest.version));
  }
  u32 id_version = 0;
  REX_MANIFEST_TRY(id_version, GetU32(*pack, "id_version"));
  if (id_version != kTextureIdVersion) {
    return std::unexpected(std::format("pack id version {} does not match {}, re-dump and rebuild",
                                       id_version, kTextureIdVersion));
  }
  manifest.name = (*pack)["name"].value_or(std::string());
  const toml::array* textures = root["texture"].as_array();
  if (!textures) {
    return manifest;
  }
  size_t index = 0;
  for (const toml::node& node : *textures) {
    const toml::table* table = node.as_table();
    std::expected<PackEntry, std::string> entry =
        table ? ParsePackEntry(*table) : std::unexpected(std::string("not a table"));
    if (entry) {
      manifest.entries.push_back(std::move(*entry));
    } else if (entry_errors) {
      std::string id = table ? (*table)["id"].value_or(std::string("?")) : std::string("?");
      entry_errors->push_back(std::format("texture #{} ({}): {}", index, id, entry.error()));
    }
    ++index;
  }
  return manifest;
}

}  // namespace rex::gpu::custom_texture
