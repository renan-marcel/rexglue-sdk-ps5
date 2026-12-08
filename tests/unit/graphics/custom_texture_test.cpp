/**
 * @file        tests/unit/graphics/custom_texture_test.cpp
 * @brief       Custom texture dumps, packs, BC formats and their validation
 *
 * Backported from the ReXGlue main branch (tests/unit/gpu/custom_texture_test.cpp) to the
 * v0.10.0 test infrastructure: plain Catch2, the v0.10.0 Xenos names, and the custom texture
 * cvars of src/graphics/flags.cpp in place of XenosSettings.
 *
 * @copyright   Copyright (c) 2026 Recapix
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <rex/cvar.h>
#include <rex/graphics/flags.h>
#include <rex/graphics/pipeline/texture/info.h>

#include "graphics/custom_texture/bc_codec.h"
#include "graphics/custom_texture/dds.h"
#include "graphics/custom_texture/dumper.h"
#include "graphics/custom_texture/file_io.h"
#include "graphics/custom_texture/manager.h"
#include "graphics/custom_texture/manifest.h"
#include "graphics/custom_texture/mipgen.h"
#include "graphics/custom_texture/pack.h"
#include "graphics/custom_texture/pack_builder.h"
#include "graphics/custom_texture/texture_id.h"
#include "graphics/custom_texture/xenos_compat.h"

namespace {

namespace ct = rex::graphics::custom_texture;
using rex::u32;
using rex::u64;
using rex::u8;
namespace xenos = rex::graphics::custom_texture::xenos;
using xenos::TextureFormat;

constexpr u32 kDimension2D = 1;
constexpr u32 kDimension3D = 2;
constexpr u32 kDimensionCube = 3;
constexpr u32 kEndian8in32 = 2;

ct::GuestTextureDesc MakeDesc(TextureFormat format, u32 width, u32 height, bool tiled,
                              u32 endianness, u32 layers = 1, u32 dimension = kDimension2D) {
  ct::GuestTextureDesc desc;
  desc.format = static_cast<u32>(format);
  desc.dimension = dimension;
  desc.width = width;
  desc.height = height;
  desc.depth_or_array_size = layers;
  desc.pitch = (width + 31) / 32;
  desc.tiled = tiled;
  desc.endianness = endianness;
  return desc;
}

xenos::GuestTextureLayout GetLayout(const ct::GuestTextureDesc& desc) {
  return xenos::GetGuestTextureLayout(
      static_cast<xenos::DataDimension>(desc.dimension), desc.pitch, desc.width, desc.height,
      desc.depth_or_array_size, desc.tiled, static_cast<TextureFormat>(desc.format),
      desc.packed_mips, true, desc.mip_max_level);
}

/** RGBA texel the guest data of the tests holds at a position. */
std::array<u8, 4> TestTexel(u32 x, u32 y, u32 layer, u8 seed) {
  return {static_cast<u8>(x * 7 + seed), static_cast<u8>(y * 13 + layer * 31),
          static_cast<u8>((x ^ y) + seed), 255};
}

/** Guest memory of a linear or tiled k_8_8_8_8 texture, stored big endian (k8in32). */
std::vector<u8> MakeGuestRgba8(const ct::GuestTextureDesc& desc, u8 seed) {
  xenos::GuestTextureLayout layout = GetLayout(desc);
  std::vector<u8> data(layout.base.level_data_extent_bytes, 0);
  u32 pitch_blocks = layout.base.row_pitch_bytes / 4;
  for (u32 layer = 0; layer < desc.depth_or_array_size; ++layer) {
    for (u32 y = 0; y < desc.height; ++y) {
      for (u32 x = 0; x < desc.width; ++x) {
        size_t offset = layer * layout.base.array_slice_stride_bytes;
        offset += desc.tiled
                      ? static_cast<size_t>(xenos::GetTiledOffset2D(
                            static_cast<rex::i32>(x), static_cast<rex::i32>(y), pitch_blocks, 2))
                      : y * layout.base.row_pitch_bytes + x * 4;
        auto texel = TestTexel(x, y, layer, seed);
        // k8in32: the guest word holds the bytes reversed.
        for (u32 b = 0; b < 4; ++b) {
          data[offset + b] = texel[3 - b];
        }
      }
    }
  }
  return data;
}

void WriteFile(const std::filesystem::path& path, const std::vector<u8>& data) {
  std::ofstream file(path, std::ios::binary);
  file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

ct::FormatSupport AllFormats() {
  ct::FormatSupport support;
  support.supported.fill(true);
  return support;
}

ct::PackEntry MakeEntry(const ct::GuestTextureDesc& desc, ct::Format format, u32 scale) {
  ct::PackEntry entry;
  entry.id = 1;
  entry.file = "textures/0000000000000001.dds";
  entry.format = format;
  entry.width = desc.width * scale;
  entry.height = desc.height * scale;
  entry.mip_levels = 1;
  entry.array_size = desc.depth_or_array_size;
  entry.cube = desc.dimension == kDimensionCube;
  entry.data_size = 1;
  entry.data_hash = "0";
  entry.guest_format = desc.format;
  entry.guest_dimension = desc.dimension;
  entry.guest_width = desc.width;
  entry.guest_height = desc.height;
  entry.guest_array_size = desc.depth_or_array_size;
  return entry;
}

/** A fresh, empty folder under the system temporary folder, removed with its contents. */
struct TempFolder {
  explicit TempFolder(std::string_view prefix) {
    static u32 counter = 0;
    auto base = std::filesystem::temp_directory_path();
    do {
      path = base / (std::string(prefix) + std::to_string(std::random_device{}()) + "_" +
                     std::to_string(counter++));
    } while (std::filesystem::exists(path));
    std::filesystem::create_directories(path);
  }
  ~TempFolder() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
  TempFolder(const TempFolder&) = delete;
  TempFolder& operator=(const TempFolder&) = delete;

  std::filesystem::path path;
};

}  // namespace

// Identifiers.

TEST_CASE("Texture ids depend on the guest data and metadata, not the address",
              "[gpu][custom_texture]") {
  auto desc = MakeDesc(TextureFormat::k_8_8_8_8, 8, 8, false, kEndian8in32);
  std::vector<u8> data = MakeGuestRgba8(desc, 1);
  u64 id = ct::ComputeTextureId(desc, data);
  CHECK(ct::ComputeTextureId(desc, data) == id);

  std::vector<u8> changed = data;
  changed[5] ^= 1;
  CHECK(ct::ComputeTextureId(desc, changed) != id);

  auto other_format = desc;
  other_format.format = static_cast<u32>(TextureFormat::k_DXT1);
  CHECK(ct::ComputeTextureId(other_format, data) != id);
  auto other_size = desc;
  other_size.height = 4;
  CHECK(ct::ComputeTextureId(other_size, data) != id);
}

TEST_CASE("Texture ids format as 16 hex digits and parse back", "[gpu][custom_texture]") {
  CHECK(ct::FormatTextureId(0x0123456789ABCDEFull) == "0123456789abcdef");
  CHECK(ct::ParseTextureId("0123456789ABCDEF") == 0x0123456789ABCDEFull);
  CHECK_FALSE(ct::ParseTextureId("0123"));
  CHECK_FALSE(ct::ParseTextureId("0123456789abcdeg"));
}

// Manifests.

TEST_CASE("Dump manifests round trip through TOML", "[gpu][custom_texture]") {
  ct::DumpManifest manifest;
  manifest.id = 0xABCDEF0123456789ull;
  manifest.guest = MakeDesc(TextureFormat::k_DXT4_5, 256, 128, true, 1, 6, kDimensionCube);
  manifest.guest.mip_max_level = 7;
  manifest.guest.packed_mips = true;
  manifest.format = ct::Format::kBC3;
  manifest.file = "abcdef0123456789.dds";
  manifest.preview = "abcdef0123456789.png";
  manifest.width = 256;
  manifest.height = 128;
  manifest.array_size = 6;
  manifest.cube = true;
  manifest.data_size = 1234;
  manifest.data_hash = "00112233aabbccdd";
  auto parsed = ct::ParseDumpManifest(ct::SerializeDumpManifest(manifest));
  REQUIRE(parsed);
  CHECK(parsed->id == manifest.id);
  CHECK(parsed->guest == manifest.guest);
  CHECK(parsed->format == ct::Format::kBC3);
  CHECK(parsed->file == manifest.file);
  CHECK(parsed->preview == manifest.preview);
  CHECK(parsed->cube);
  CHECK(parsed->data_size == 1234);
  CHECK(parsed->data_hash == manifest.data_hash);
}

TEST_CASE("Invalid dump manifests are rejected with the cause", "[gpu][custom_texture]") {
  CHECK_FALSE(ct::ParseDumpManifest("version = 1\n"));
  CHECK_FALSE(ct::ParseDumpManifest("not toml ["));
  ct::DumpManifest manifest;
  manifest.id = 1;
  manifest.guest = MakeDesc(TextureFormat::k_8, 4, 4, false, 0);
  manifest.format = ct::Format::kR8Unorm;
  manifest.file = "../escape.dds";
  manifest.width = manifest.height = 4;
  manifest.data_size = 10;
  manifest.data_hash = "0";
  auto escaped = ct::ParseDumpManifest(ct::SerializeDumpManifest(manifest));
  REQUIRE_FALSE(escaped);
  CHECK(escaped.error().find("file") != std::string::npos);
}

TEST_CASE("Pack manifests keep valid entries and report invalid ones",
              "[gpu][custom_texture]") {
  ct::PackManifest manifest;
  manifest.name = "test";
  ct::PackEntry entry =
      MakeEntry(MakeDesc(TextureFormat::k_DXT1, 64, 32, true, 1), ct::Format::kBC7, 2);
  entry.data_size = 999;
  entry.data_hash = "0011223344556677";
  manifest.entries.push_back(entry);
  std::string text = ct::SerializePackManifest(manifest);
  auto parsed = ct::ParsePackManifest(text);
  REQUIRE(parsed);
  REQUIRE(parsed->entries.size() == 1);
  CHECK(parsed->entries[0].format == ct::Format::kBC7);
  CHECK(parsed->entries[0].width == 128);
  CHECK(parsed->entries[0].guest_format == static_cast<u32>(TextureFormat::k_DXT1));

  text += "\n[[texture]]\nid = \"zz\"\n";
  std::vector<std::string> errors;
  parsed = ct::ParsePackManifest(text, &errors);
  REQUIRE(parsed);
  CHECK(parsed->entries.size() == 1);
  REQUIRE(errors.size() == 1);
  CHECK(errors[0].find("zz") != std::string::npos);

  CHECK_FALSE(ct::ParsePackManifest("[pack]\nversion = 1\nid_version = 99\n"));

  // Entries cannot name files outside the pack.
  for (const char* outside : {"../x.dds", "/x.dds", "C:/x.dds", "\\\\server\\x.dds"}) {
    ct::PackManifest escaping = manifest;
    escaping.entries[0].file = outside;
    errors.clear();
    parsed = ct::ParsePackManifest(ct::SerializePackManifest(escaping), &errors);
    REQUIRE(parsed);
    CHECK(parsed->entries.empty());
    CHECK(errors.size() == 1);
  }
}

// DDS.

TEST_CASE("DDS images round trip with arrays, cubes and levels", "[gpu][custom_texture]") {
  for (bool cube : {false, true}) {
    ct::DdsImage image;
    image.format = ct::Format::kBC7;
    image.width = 16;
    image.height = 16;
    image.mip_count = 5;
    image.array_size = cube ? 6 : 3;
    image.is_cube = cube;
    image.data.resize(image.GetExpectedDataSize());
    for (size_t i = 0; i < image.data.size(); ++i) {
      image.data[i] = static_cast<u8>(i * 31);
    }
    auto file = ct::WriteDds(image);
    REQUIRE(file);
    auto parsed = ct::ParseDds(*file);
    REQUIRE(parsed);
    CHECK(parsed->format == ct::Format::kBC7);
    CHECK(parsed->mip_count == 5);
    CHECK(parsed->array_size == image.array_size);
    CHECK(parsed->is_cube == cube);
    CHECK(parsed->data == image.data);
  }
}

TEST_CASE("Truncated and volume DDS files are refused", "[gpu][custom_texture]") {
  ct::DdsImage image;
  image.format = ct::Format::kBC1;
  image.width = image.height = 8;
  image.data.resize(image.GetExpectedDataSize());
  auto file = ct::WriteDds(image);
  REQUIRE(file);
  std::vector<u8> truncated(file->begin(), file->end() - 1);
  CHECK_FALSE(ct::ParseDds(truncated));
  std::vector<u8> volume = *file;
  volume[4 + 108] |= 0x00;  // caps
  volume[4 + 110] |= 0x20;  // caps2 DDSCAPS2_VOLUME 0x200000
  CHECK_FALSE(ct::ParseDds(volume));
  CHECK_FALSE(ct::ParseDds(std::vector<u8>{'D', 'D', 'S'}));
}

// Guest data extraction.

TEST_CASE("Linear guest textures are byte swapped and copied row by row",
              "[gpu][custom_texture]") {
  auto desc = MakeDesc(TextureFormat::k_8_8_8_8, 8, 4, false, kEndian8in32);
  auto data = MakeGuestRgba8(desc, 3);
  auto image = ct::ExtractGuestBaseLevel(desc, data);
  REQUIRE(image);
  REQUIRE(image->format == ct::Format::kR8G8B8A8Unorm);
  for (u32 y = 0; y < 4; ++y) {
    for (u32 x = 0; x < 8; ++x) {
      auto expected = TestTexel(x, y, 0, 3);
      CHECK(std::memcmp(image->data.data() + (y * 8 + x) * 4, expected.data(), 4) == 0);
    }
  }
}

TEST_CASE("Tiled guest array textures untile every layer", "[gpu][custom_texture]") {
  auto desc = MakeDesc(TextureFormat::k_8_8_8_8, 64, 32, true, kEndian8in32, 2);
  auto data = MakeGuestRgba8(desc, 9);
  auto image = ct::ExtractGuestBaseLevel(desc, data);
  REQUIRE(image);
  REQUIRE(image->array_size == 2);
  bool all_match = true;
  for (u32 layer = 0; layer < 2; ++layer) {
    const u8* layer_data = image->data.data() + image->GetSubresourceOffset(layer, 0);
    for (u32 y = 0; y < 32; ++y) {
      for (u32 x = 0; x < 64; ++x) {
        auto expected = TestTexel(x, y, layer, 9);
        all_match &= std::memcmp(layer_data + (y * 64 + x) * 4, expected.data(), 4) == 0;
      }
    }
  }
  CHECK(all_match);
}

TEST_CASE("Byte formats swap whole words, not single texels", "[gpu][custom_texture]") {
  auto desc = MakeDesc(TextureFormat::k_8, 8, 1, false, kEndian8in32);
  auto layout = GetLayout(desc);
  std::vector<u8> data(layout.base.level_data_extent_bytes, 0);
  // Texels 0 to 7 in host order, stored as two big endian words.
  const u8 words[8] = {3, 2, 1, 0, 7, 6, 5, 4};
  std::memcpy(data.data(), words, 8);
  auto image = ct::ExtractGuestBaseLevel(desc, data);
  REQUIRE(image);
  CHECK(image->data == std::vector<u8>{0, 1, 2, 3, 4, 5, 6, 7});
}

TEST_CASE("3D textures and formats without a lossless mapping are not extracted",
              "[gpu][custom_texture]") {
  auto volume = MakeDesc(TextureFormat::k_8_8_8_8, 8, 8, false, 0, 4, kDimension3D);
  CHECK_FALSE(ct::ExtractGuestBaseLevel(volume, std::vector<u8>(1 << 16)));
  auto unsupported = MakeDesc(TextureFormat::k_CTX1, 8, 8, false, 0);
  CHECK_FALSE(ct::ExtractGuestBaseLevel(unsupported, std::vector<u8>(1 << 16)));
  auto truncated = MakeDesc(TextureFormat::k_8_8_8_8, 64, 64, false, 0);
  CHECK_FALSE(ct::ExtractGuestBaseLevel(truncated, std::vector<u8>(16)));
}

// Dumping.

TEST_CASE("Textures are dumped once, also across sessions", "[gpu][custom_texture]") {
  TempFolder folder("rex_custom_texture_");
  auto desc = MakeDesc(TextureFormat::k_8_8_8_8, 8, 8, false, kEndian8in32);
  auto data = MakeGuestRgba8(desc, 1);
  u64 id = ct::ComputeTextureId(desc, data);
  std::string stem = ct::FormatTextureId(id);
  {
    ct::TextureDumper dumper({folder.path, true, 0});
    REQUIRE(dumper.Initialize() == 0u);
    auto first = dumper.Dump(desc, data, id);
    CHECK(first.status == ct::DumpStatus::kDumped);
    CHECK(dumper.Dump(desc, data, id).status == ct::DumpStatus::kDuplicate);
  }
  CHECK(std::filesystem::exists(folder.path / (stem + ".dds")));
  CHECK(std::filesystem::exists(folder.path / (stem + ".png")));
  REQUIRE(ct::TextureDumper::ValidateDump(folder.path, id));

  ct::TextureDumper next_session({folder.path, true, 0});
  CHECK(next_session.Initialize() == 1u);
  CHECK(next_session.Dump(desc, data, id).status == ct::DumpStatus::kDuplicate);
}

TEST_CASE("Incomplete dumps are not valid and are dumped again", "[gpu][custom_texture]") {
  TempFolder folder("rex_custom_texture_");
  auto desc = MakeDesc(TextureFormat::k_8_8_8_8, 8, 8, false, kEndian8in32);
  auto data = MakeGuestRgba8(desc, 2);
  u64 id = ct::ComputeTextureId(desc, data);
  std::string stem = ct::FormatTextureId(id);
  {
    ct::TextureDumper dumper({folder.path, false, 0});
    REQUIRE(dumper.Initialize());
    REQUIRE(dumper.Dump(desc, data, id).status == ct::DumpStatus::kDumped);
  }
  // An interrupted rewrite: the image changed and a temporary file was left behind.
  WriteFile(folder.path / (stem + ".dds"), {1, 2, 3});
  WriteFile(folder.path / (stem + ".dds.123" + std::string(ct::kTempFileSuffix)), {9});
  CHECK_FALSE(ct::TextureDumper::ValidateDump(folder.path, id));

  ct::TextureDumper dumper({folder.path, false, 0});
  CHECK(dumper.Initialize() == 0u);
  CHECK_FALSE(std::filesystem::exists(folder.path /
                                      (stem + ".dds.123" + std::string(ct::kTempFileSuffix))));
  CHECK(dumper.Dump(desc, data, id).status == ct::DumpStatus::kDumped);
  CHECK(ct::TextureDumper::ValidateDump(folder.path, id));
}

TEST_CASE("Dumping refuses unsupported textures once and respects the limit",
              "[gpu][custom_texture]") {
  TempFolder folder("rex_custom_texture_");
  ct::TextureDumper dumper({folder.path, false, 1});
  REQUIRE(dumper.Initialize());
  auto ctx1 = MakeDesc(TextureFormat::k_CTX1, 8, 8, false, 0);
  CHECK(dumper.Dump(ctx1, std::vector<u8>(4096), 1).status == ct::DumpStatus::kUnsupportedFormat);
  CHECK(dumper.Dump(ctx1, std::vector<u8>(4096), 1).status == ct::DumpStatus::kDuplicate);
  auto desc = MakeDesc(TextureFormat::k_8_8_8_8, 8, 8, false, 0);
  CHECK(dumper.Dump(desc, MakeGuestRgba8(desc, 1), 2).status == ct::DumpStatus::kDumped);
  CHECK(dumper.Dump(desc, MakeGuestRgba8(desc, 2), 3).status == ct::DumpStatus::kLimitReached);
}

// BC formats.

TEST_CASE("BC1 to BC5 and BC7 encode and decode close to the source", "[gpu][custom_texture]") {
  ct::BlockRgba8 block;
  for (u32 i = 0; i < 16; ++i) {
    block[i * 4 + 0] = static_cast<u8>(i * 16);
    block[i * 4 + 1] = static_cast<u8>(255 - i * 16);
    block[i * 4 + 2] = static_cast<u8>(64 + i * 4);
    block[i * 4 + 3] = static_cast<u8>(255 - i * 8);
  }
  auto max_error = [&](const ct::BlockRgba8& decoded, u32 components) {
    int error = 0;
    for (u32 i = 0; i < 16; ++i) {
      for (u32 c = 0; c < 4; ++c) {
        if (components & (1u << c)) {
          error = std::max(error, std::abs(decoded[i * 4 + c] - block[i * 4 + c]));
        }
      }
    }
    return error;
  };
  // The block spreads 16 values over 0 to 240: with 4 palette entries (BC1 to BC3 color) the
  // best error is about 240 / 3 / 2 = 40, with 8 (BC3 alpha, BC4, BC5) about 17, with 16 (BC7
  // mode 6) about 8, plus endpoint quantization.
  u8 encoded[16];
  ct::BlockRgba8 decoded;
  ct::EncodeBlockBC1(block, encoded, false);
  ct::DecodeBlockBC1(encoded, decoded);
  CHECK(max_error(decoded, 0b0111) <= 44);
  ct::EncodeBlockBC2(block, encoded);
  ct::DecodeBlockBC2(encoded, decoded);
  CHECK(max_error(decoded, 0b1111) <= 44);
  ct::EncodeBlockBC3(block, encoded);
  ct::DecodeBlockBC3(encoded, decoded);
  CHECK(max_error(decoded, 0b1111) <= 44);
  CHECK(max_error(decoded, 0b1000) <= 20);
  decoded.fill(0);
  ct::EncodeBlockBC4(block, encoded);
  ct::DecodeBlockBC4(encoded, decoded);
  CHECK(max_error(decoded, 0b0001) <= 20);
  ct::EncodeBlockBC5(block, encoded);
  ct::DecodeBlockBC5(encoded, decoded);
  CHECK(max_error(decoded, 0b0011) <= 20);
  ct::EncodeBlockBC7(block, encoded);
  REQUIRE(ct::DecodeBlockBC7Mode6(encoded, decoded));
  CHECK(max_error(decoded, 0b1111) <= 12);

  // A smooth block, as most texture blocks are, comes back close for every format.
  for (u32 i = 0; i < 16; ++i) {
    block[i * 4 + 0] = static_cast<u8>(100 + i);
    block[i * 4 + 1] = static_cast<u8>(150 - i);
    block[i * 4 + 2] = static_cast<u8>(60 + i / 2);
    block[i * 4 + 3] = static_cast<u8>(200 + i);
  }
  ct::EncodeBlockBC1(block, encoded, false);
  ct::DecodeBlockBC1(encoded, decoded);
  CHECK(max_error(decoded, 0b0111) <= 6);
  ct::EncodeBlockBC3(block, encoded);
  ct::DecodeBlockBC3(encoded, decoded);
  CHECK(max_error(decoded, 0b1111) <= 6);
  ct::EncodeBlockBC5(block, encoded);
  ct::DecodeBlockBC5(encoded, decoded);
  CHECK(max_error(decoded, 0b0011) <= 3);
  ct::EncodeBlockBC7(block, encoded);
  REQUIRE(ct::DecodeBlockBC7Mode6(encoded, decoded));
  CHECK(max_error(decoded, 0b1111) <= 3);
}

TEST_CASE("BC1 keeps punch through alpha", "[gpu][custom_texture]") {
  ct::BlockRgba8 block{};
  for (u32 i = 0; i < 16; ++i) {
    block[i * 4 + 0] = 200;
    block[i * 4 + 3] = (i & 1) ? 0 : 255;
  }
  u8 encoded[8];
  ct::BlockRgba8 decoded;
  ct::EncodeBlockBC1(block, encoded, true);
  ct::DecodeBlockBC1(encoded, decoded);
  for (u32 i = 0; i < 16; ++i) {
    CHECK(decoded[i * 4 + 3] == block[i * 4 + 3]);
  }
}

TEST_CASE("BC6H mode 11 keeps HDR values within half float tolerance",
              "[gpu][custom_texture]") {
  ct::BlockRgbaF block;
  for (u32 i = 0; i < 16; ++i) {
    float value = 0.5f + static_cast<float>(i) * 0.5f;
    block[i * 4 + 0] = value;
    block[i * 4 + 1] = value * 0.5f;
    block[i * 4 + 2] = value * 2.0f;
    block[i * 4 + 3] = 1.0f;
  }
  u8 encoded[16];
  ct::EncodeBlockBC6H(block, encoded);
  ct::BlockRgbaF decoded;
  REQUIRE(ct::DecodeBlockBC6HMode11(encoded, decoded));
  for (u32 i = 0; i < 16; ++i) {
    for (u32 c = 0; c < 3; ++c) {
      float expected = block[i * 4 + c];
      CHECK(std::abs(decoded[i * 4 + c] - expected) <= expected * 0.25f + 0.05f);
    }
  }
  CHECK(decoded[3] == 1.0f);
  CHECK(ct::HalfToFloat(ct::FloatToHalf(3.5f)) == 3.5f);
  CHECK(ct::HalfToFloat(ct::FloatToHalf(1e6f)) > 65000.0f);
}

TEST_CASE("Pack formats must provide the components of the guest format",
              "[gpu][custom_texture]") {
  auto ok = [](ct::Format format, TextureFormat guest) {
    return ct::CheckFormatCompatibility(format, static_cast<u32>(guest)).empty();
  };
  CHECK(ok(ct::Format::kBC7, TextureFormat::k_DXT4_5));
  CHECK(ok(ct::Format::kBC1, TextureFormat::k_DXT1));
  CHECK(ok(ct::Format::kBC5, TextureFormat::k_DXN));
  CHECK(ok(ct::Format::kBC4, TextureFormat::k_DXT5A));
  CHECK(ok(ct::Format::kBC7, TextureFormat::k_8));
  CHECK(ok(ct::Format::kBC6H, TextureFormat::k_16_16_16_16_FLOAT));
  CHECK_FALSE(ok(ct::Format::kBC4, TextureFormat::k_DXT4_5));
  CHECK_FALSE(ok(ct::Format::kBC5, TextureFormat::k_8_8_8_8));
  CHECK_FALSE(ok(ct::Format::kBC6H, TextureFormat::k_DXT1));
  CHECK_FALSE(ok(ct::Format::kR8G8B8A8Unorm, TextureFormat::k_8_8_8_8));
  CHECK(ct::ChooseDefaultFormat(static_cast<u32>(TextureFormat::k_DXN)) == ct::Format::kBC5);
  CHECK(ct::ChooseDefaultFormat(static_cast<u32>(TextureFormat::k_DXT5A)) == ct::Format::kBC4);
  CHECK(ct::ChooseDefaultFormat(static_cast<u32>(TextureFormat::k_16_16_16_16_FLOAT)) ==
        ct::Format::kBC6H);
  CHECK(ct::ChooseDefaultFormat(static_cast<u32>(TextureFormat::k_DXT1)) == ct::Format::kBC7);
}

// Validation against the guest texture and the device.

TEST_CASE("Replacements are validated against the guest texture, device and limits",
              "[gpu][custom_texture]") {
  auto guest = MakeDesc(TextureFormat::k_DXT1, 128, 64, true, 1);
  ct::ReplacementLimits limits;
  auto status = [&](const ct::PackEntry& entry, const ct::FormatSupport& support,
                    u64 used = 0) -> ct::ReplacementStatus {
    auto result = ct::ValidateEntry(entry, guest, support, limits, used);
    return result ? ct::ReplacementStatus::kApplied : result.error().status;
  };
  ct::PackEntry entry = MakeEntry(guest, ct::Format::kBC7, 4);
  CHECK(status(entry, AllFormats()) == ct::ReplacementStatus::kApplied);

  // BC1 to BC5 support does not imply BC7.
  ct::FormatSupport no_bc7 = AllFormats();
  no_bc7.Set(ct::Format::kBC7, false);
  CHECK(status(entry, no_bc7) == ct::ReplacementStatus::kUnsupportedFormat);

  ct::PackEntry stretched = entry;
  stretched.height = entry.height * 2;
  CHECK(status(stretched, AllFormats()) == ct::ReplacementStatus::kInvalidEntry);

  ct::PackEntry huge = MakeEntry(guest, ct::Format::kBC7, 64);
  CHECK(status(huge, AllFormats()) == ct::ReplacementStatus::kTooLarge);

  CHECK(status(entry, AllFormats(), limits.memory_budget_bytes) ==
        ct::ReplacementStatus::kMemoryLimit);

  ct::PackEntry other = entry;
  other.guest_width = 64;
  CHECK(status(other, AllFormats()) == ct::ReplacementStatus::kGuestMismatch);

  ct::PackEntry hdr = MakeEntry(guest, ct::Format::kBC6H, 1);
  CHECK(status(hdr, AllFormats()) == ct::ReplacementStatus::kIncompatibleFormat);

  auto volume = MakeDesc(TextureFormat::k_DXT1, 16, 16, true, 1, 4, kDimension3D);
  CHECK_FALSE(
      ct::ValidateEntry(MakeEntry(volume, ct::Format::kBC1, 1), volume, AllFormats(), limits, 0));
}

// Offline building.

namespace {

/** Dumps a k_8_8_8_8 texture and returns its id and manifest. */
ct::DumpManifest DumpTexture(const std::filesystem::path& folder, u32 width, u32 height, u8 seed) {
  auto desc = MakeDesc(TextureFormat::k_8_8_8_8, width, height, false, kEndian8in32);
  auto data = MakeGuestRgba8(desc, seed);
  u64 id = ct::ComputeTextureId(desc, data);
  ct::TextureDumper dumper({folder, true, 0});
  REQUIRE(dumper.Initialize());
  REQUIRE(dumper.Dump(desc, data, id).status == ct::DumpStatus::kDumped);
  auto manifest = ct::TextureDumper::ValidateDump(folder, id);
  REQUIRE(manifest);
  return *manifest;
}

std::vector<u8> MakeRgba(u32 width, u32 height, u8 alpha) {
  std::vector<u8> rgba(static_cast<size_t>(width) * height * 4);
  for (size_t i = 0; i < rgba.size(); i += 4) {
    rgba[i] = static_cast<u8>(i);
    rgba[i + 1] = static_cast<u8>(i >> 3);
    rgba[i + 2] = 128;
    rgba[i + 3] = alpha;
  }
  return rgba;
}

}  // namespace

TEST_CASE("Sources are validated before encoding", "[gpu][custom_texture]") {
  TempFolder folder("rex_custom_texture_");
  ct::DumpManifest dump = DumpTexture(folder.path, 16, 8, 4);
  ct::SourceImage source;
  source.width = 32;
  source.height = 16;
  source.rgba8 = MakeRgba(32, 16, 255);
  ct::BuildSettings settings;
  settings.format = ct::Format::kBC7;
  auto image = ct::BuildReplacementImage(dump, nullptr, source, settings);
  REQUIRE(image);
  CHECK(image->mip_count == 6);
  CHECK(image->format == ct::Format::kBC7);

  settings.mips = ct::MipMode::kNone;
  image = ct::BuildReplacementImage(dump, nullptr, source, settings);
  REQUIRE(image);
  CHECK(image->mip_count == 1);

  ct::SourceImage stretched = source;
  stretched.height = 32;
  stretched.rgba8 = MakeRgba(32, 32, 255);
  CHECK_FALSE(ct::BuildReplacementImage(dump, nullptr, stretched, settings));

  ct::SourceImage translucent = source;
  translucent.rgba8 = MakeRgba(32, 16, 128);
  ct::BuildSettings bc1 = settings;
  bc1.format = ct::Format::kBC1;
  auto refused = ct::BuildReplacementImage(dump, nullptr, translucent, bc1);
  REQUIRE_FALSE(refused);
  CHECK(refused.error().find("BC1") != std::string::npos);

  ct::BuildSettings bc4 = settings;
  bc4.format = ct::Format::kBC4;
  CHECK_FALSE(ct::BuildReplacementImage(dump, nullptr, source, bc4));

  ct::SourceImage hdr;
  hdr.width = 32;
  hdr.height = 16;
  hdr.hdr = true;
  hdr.rgba_float.assign(32 * 16 * 4, 4.0f);
  CHECK_FALSE(ct::BuildReplacementImage(dump, nullptr, hdr, settings));
}

TEST_CASE("Sources without alpha cannot replace textures that use it",
              "[gpu][custom_texture]") {
  TempFolder folder("rex_custom_texture_");
  ct::DumpManifest dump = DumpTexture(folder.path, 8, 8, 5);
  ct::DdsImage original;
  original.format = ct::Format::kR8G8B8A8Unorm;
  original.width = original.height = 8;
  original.data = MakeRgba(8, 8, 100);
  ct::SourceImage source;
  source.width = source.height = 16;
  source.channels = 3;
  source.rgba8 = MakeRgba(16, 16, 255);
  ct::BuildSettings settings;
  CHECK_FALSE(ct::BuildReplacementImage(dump, &original, source, settings));
  source.channels = 4;
  CHECK(ct::BuildReplacementImage(dump, &original, source, settings));
}

TEST_CASE("Pre-encoded sources are never re-encoded", "[gpu][custom_texture]") {
  TempFolder folder("rex_custom_texture_");
  ct::DumpManifest dump = DumpTexture(folder.path, 8, 8, 6);
  ct::DdsImage encoded;
  encoded.format = ct::Format::kBC3;
  encoded.width = encoded.height = 16;
  encoded.mip_count = 1;
  encoded.data.resize(encoded.GetExpectedDataSize());
  ct::SourceImage source;
  source.width = source.height = 16;
  source.dds = encoded;
  ct::BuildSettings settings;
  settings.mips = ct::MipMode::kKeep;
  auto kept = ct::BuildReplacementImage(dump, nullptr, source, settings);
  REQUIRE(kept);
  CHECK(kept->format == ct::Format::kBC3);
  settings.format = ct::Format::kBC7;
  CHECK_FALSE(ct::BuildReplacementImage(dump, nullptr, source, settings));
  settings.format.reset();
  settings.mips = ct::MipMode::kGenerate;
  CHECK_FALSE(ct::BuildReplacementImage(dump, nullptr, source, settings));
}

TEST_CASE("Mip filters average color in linear light and renormalize normals",
              "[gpu][custom_texture]") {
  std::vector<u8> rgba = {0, 0, 0, 255, 255, 255, 255, 255, 0, 0, 0, 255, 255, 255, 255, 255};
  auto color = ct::GenerateMips(2, 2, rgba, 2, ct::MipFilter::kColor);
  REQUIRE(color.size() == 2);
  CHECK(color[1].rgba[0] > 180);  // sRGB mid grey of linear 0.5.
  auto linear = ct::GenerateMips(2, 2, rgba, 2, ct::MipFilter::kLinear);
  CHECK(std::abs(linear[1].rgba[0] - 128) <= 1);
  std::vector<u8> normals = {255, 128, 128, 255, 128, 255, 128, 255,
                             255, 128, 128, 255, 128, 255, 128, 255};
  auto normal = ct::GenerateMips(2, 2, normals, 2, ct::MipFilter::kNormal);
  float x = normal[1].rgba[0] / 127.5f - 1.0f, y = normal[1].rgba[1] / 127.5f - 1.0f,
        z = normal[1].rgba[2] / 127.5f - 1.0f;
  CHECK(std::abs(std::sqrt(x * x + y * y + z * z) - 1.0f) < 0.05f);
}

TEST_CASE("Build profiles resolve the first matching rule", "[gpu][custom_texture]") {
  auto profile = ct::ParseBuildProfile(R"(
[default]
format = "BC1"
mips = "none"

[[rule]]
guest_format = "k_8_8_8_8"
format = "BC7"
mip_filter = "linear"

[[rule]]
guest_format = "k_8_8_8_8"
format = "BC3"
)");
  REQUIRE(profile);
  ct::DumpManifest dump;
  dump.guest.format = static_cast<u32>(TextureFormat::k_8_8_8_8);
  auto settings = ct::ResolveBuildSettings(*profile, dump);
  CHECK(settings.format == ct::Format::kBC7);
  CHECK(settings.mips == ct::MipMode::kNone);
  CHECK(settings.mip_filter == ct::MipFilter::kLinear);
  dump.guest.format = static_cast<u32>(TextureFormat::k_DXT1);
  CHECK(ct::ResolveBuildSettings(*profile, dump).format == ct::Format::kBC1);
  CHECK_FALSE(ct::ParseBuildProfile("[[rule]]\nformat = \"BC7\"\n"));
  CHECK_FALSE(ct::ParseBuildProfile("[default]\nformat = \"RGBA8\"\n"));
}

TEST_CASE("A pack builds from dumps, loads, and rejects corrupt files",
              "[gpu][custom_texture]") {
  TempFolder folder("rex_custom_texture_");
  std::filesystem::path dump_folder = folder.path / "dump";
  std::filesystem::path input_folder = folder.path / "input";
  std::filesystem::path pack_folder = folder.path / "pack";
  std::filesystem::create_directories(input_folder);
  ct::DumpManifest good = DumpTexture(dump_folder, 8, 8, 7);
  ct::DumpManifest bad = DumpTexture(dump_folder, 8, 4, 8);
  DumpTexture(dump_folder, 4, 4, 9);  // No edited image, left out.

  // Upscaled 2x, written as PNG, which also checks the preview encoder against stb_image.
  WriteFile(input_folder / (ct::FormatTextureId(good.id) + ".png"),
            ct::EncodePngRgba8(16, 16, MakeRgba(16, 16, 255)));
  WriteFile(input_folder / (ct::FormatTextureId(bad.id) + ".png"),
            ct::EncodePngRgba8(16, 16, MakeRgba(16, 16, 255)));

  ct::BuildOptions options;
  options.dump_directory = dump_folder;
  options.input_directory = input_folder;
  options.output_directory = pack_folder;
  options.name = "unit";
  options.profile.defaults.format = ct::Format::kBC7;
  auto report = ct::BuildPack(options);
  REQUIRE(report);
  CHECK(report->built == 1);
  CHECK(report->failed == 1);
  CHECK(report->no_source == 1);
  auto failed = std::find_if(report->items.begin(), report->items.end(), [](const auto& item) {
    return item.result == ct::BuildItem::Result::kFailed;
  });
  REQUIRE(failed != report->items.end());
  CHECK(failed->id == bad.id);
  CHECK(failed->file == ct::FormatTextureId(bad.id) + ".png");

  std::vector<std::string> warnings;
  auto pack = ct::ReplacementPack::Load(pack_folder, &warnings);
  REQUIRE(pack);
  CHECK(warnings.empty());
  CHECK(pack->size() == 1);
  const ct::PackEntry* entry = pack->Find(good.id);
  REQUIRE(entry);
  CHECK(entry->width == 16);
  CHECK(entry->mip_levels == 5);
  auto image = pack->LoadImage(*entry);
  REQUIRE(image);
  CHECK(image->format == ct::Format::kBC7);
  auto checks = ct::VerifyPack(pack_folder, nullptr);
  REQUIRE(checks);
  REQUIRE(checks->size() == 1);
  CHECK((*checks)[0].error.empty());

  // A modified file no longer matches the manifest.
  auto bytes = ct::ReadWholeFile(pack_folder / entry->file);
  REQUIRE(bytes);
  (*bytes)[bytes->size() - 1] ^= 0xFF;
  WriteFile(pack_folder / entry->file, *bytes);
  auto corrupt = pack->LoadImage(*entry);
  REQUIRE_FALSE(corrupt);
  CHECK(corrupt.error().status == ct::ReplacementStatus::kCorruptData);

  CHECK_FALSE(ct::ReplacementPack::Load(folder.path / "missing", nullptr));
}

TEST_CASE("The manager applies valid replacements and falls back otherwise",
              "[gpu][custom_texture]") {
  TempFolder folder("rex_custom_texture_");
  std::filesystem::path dump_folder = folder.path / "dump";
  std::filesystem::path input_folder = folder.path / "input";
  std::filesystem::path pack_folder = folder.path / "pack";
  std::filesystem::create_directories(input_folder);
  ct::DumpManifest dump = DumpTexture(dump_folder, 8, 8, 10);
  WriteFile(input_folder / (ct::FormatTextureId(dump.id) + ".png"),
            ct::EncodePngRgba8(32, 32, MakeRgba(32, 32, 255)));
  ct::BuildOptions options;
  options.dump_directory = dump_folder;
  options.input_directory = input_folder;
  options.output_directory = pack_folder;
  REQUIRE(ct::BuildPack(options));

  ct::ManagerConfig config;
  config.replace_enabled = true;
  config.pack_directory = pack_folder;
  ct::CustomTextureManager manager(config);
  manager.Initialize();
  REQUIRE(manager.IsReplaceActive());
  CHECK_FALSE(manager.IsDumpActive());
  manager.SetDeviceCapabilities(AllFormats(), 16384, 2048);

  auto image = manager.AcquireReplacement(dump.guest, dump.id);
  REQUIRE(image);
  u64 size = image->GetExpectedDataSize();
  CHECK(manager.GetStats().memory_used_bytes == size);
  manager.ReportApplied(dump.id);
  manager.ReleaseReplacement(size);
  CHECK(manager.GetStats().memory_used_bytes == 0);
  CHECK(manager.GetStats().replacements_applied == 1);

  auto missing = manager.AcquireReplacement(dump.guest, dump.id ^ 1);
  REQUIRE_FALSE(missing);
  CHECK(missing.error().status == ct::ReplacementStatus::kNotInPack);
  CHECK(manager.GetStats().fallbacks == 0);

  ct::FormatSupport no_bc7 = AllFormats();
  no_bc7.Set(ct::Format::kBC7, false);
  manager.SetDeviceCapabilities(no_bc7, 16384, 2048);
  auto unsupported = manager.AcquireReplacement(dump.guest, dump.id);
  REQUIRE_FALSE(unsupported);
  CHECK(unsupported.error().status == ct::ReplacementStatus::kUnsupportedFormat);
  CHECK(manager.GetStats().unsupported_formats == 1);
  CHECK(manager.GetStats().fallbacks == 1);
  CHECK(manager.GetStats().memory_used_bytes == 0);

  manager.SetDeviceCapabilities(AllFormats(), 16384, 2048);
  auto upload = manager.AcquireReplacement(dump.guest, dump.id);
  REQUIRE(upload);
  manager.ReportUploadFailure(dump.id, upload->GetExpectedDataSize(), "allocation failed");
  CHECK(manager.GetStats().memory_used_bytes == 0);
  CHECK(manager.GetStats().fallbacks == 2);
}

TEST_CASE("Custom textures are off by default and touch nothing", "[gpu][custom_texture]") {
  // The defaults of the cvars in src/graphics/flags.cpp.
  CHECK_FALSE(REXCVAR_GET(custom_textures_dump));
  CHECK_FALSE(REXCVAR_GET(custom_textures_replace));
  CHECK_FALSE(REXCVAR_GET(custom_textures_diagnostics));

  TempFolder folder("rex_custom_texture_");
  ct::ManagerConfig config;
  config.dump_directory = folder.path / "dump";
  config.pack_directory = folder.path / "pack";
  ct::CustomTextureManager manager(config);
  manager.Initialize();
  CHECK_FALSE(manager.IsActive());
  CHECK_FALSE(std::filesystem::exists(config.dump_directory));
}

TEST_CASE("A missing pack turns replacements off and leaves dumping on",
              "[gpu][custom_texture]") {
  TempFolder folder("rex_custom_texture_");
  ct::ManagerConfig config;
  config.dump_enabled = true;
  config.dump_directory = folder.path / "dump";
  config.replace_enabled = true;
  config.pack_directory = folder.path / "no_pack";
  ct::CustomTextureManager manager(config);
  manager.Initialize();
  CHECK(manager.IsDumpActive());
  CHECK_FALSE(manager.IsReplaceActive());
  auto desc = MakeDesc(TextureFormat::k_8_8_8_8, 8, 8, false, kEndian8in32);
  auto data = MakeGuestRgba8(desc, 11);
  u64 id = manager.Identify(desc, data);
  manager.Dump(desc, data, id);
  manager.Dump(desc, data, id);
  CHECK(manager.GetStats().dumped == 1);
  CHECK(manager.GetStats().dump_duplicates == 1);
  CHECK_FALSE(manager.AcquireReplacement(desc, id));
}

// Compatibility with the ReXGlue main branch.
//
// The expected values below were produced by the main branch implementation (merge 5be5d4c1)
// from the same fixed inputs. Packs and dumps are exchanged between this backport and main's
// rex-texpack, so the ids, the dump files and the manifests must match byte for byte.

namespace {

std::vector<u8> CompatBytes(size_t size, u32 seed) {
  std::vector<u8> data(size);
  for (size_t i = 0; i < size; ++i) {
    data[i] = static_cast<u8>((i * 31 + seed * 7 + (i >> 8)) & 0xFF);
  }
  return data;
}

struct CompatCase {
  const char* name;
  TextureFormat format;
  u32 dimension, width, height, layers;
  bool tiled;
  u32 endianness;
  bool packed_mips;
  u32 mip_max_level;
  u32 guest_size;
  const char* id;
  size_t dds_size;
  const char* dds_hash;
  size_t png_size;
  const char* png_hash;
};

constexpr CompatCase kCompatCases[] = {
    {"rgba8_tiled_64x32", TextureFormat::k_8_8_8_8, kDimension2D, 64, 32, 1, true, kEndian8in32,
     false, 0, 8192, "6bd263fbea705879", 8340, "760a04e959e5296d", 8292, "cbc7f15a0e77aa58"},
    {"dxt1_linear_16x8", TextureFormat::k_DXT1, kDimension2D, 16, 8, 1, false, 1, false, 0, 288,
     "77ae04614993f845", 212, "e365d80ac39f185d", 588, "a18345c1666f9a1e"},
    {"dxt45_tiled_array3_packed", TextureFormat::k_DXT4_5, kDimension2D, 128, 64, 3, true, 1, true,
     5, 49152, "3954a6dcdcb22e75", 24724, "f446e19fab42e14f", 98569, "115401a7482b14d6"},
    {"dxn_cube_tiled_32", TextureFormat::k_DXN, kDimensionCube, 32, 32, 6, true, 1, false, 0, 98304,
     "15ff1887e0020879", 6292, "98a8277a13341e9a", 24836, "d2f8728b57b2bdf7"},
    {"r8_linear_40x20_8in32", TextureFormat::k_8, kDimension2D, 40, 20, 1, false, kEndian8in32,
     false, 0, 1256, "baa68dfdb01b919f", 948, "d0e3845158761782", 3288, "40b51adfbafc37e0"},
};

std::string ReadText(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

}  // namespace

TEST_CASE("The backport computes the same ids and dump files as the main branch",
          "[gpu][custom_texture]") {
  TempFolder folder("rex_custom_texture_");
  ct::TextureDumper dumper({folder.path, true, 0});
  REQUIRE(dumper.Initialize() == 0u);
  u32 seed = 1;
  for (const CompatCase& c : kCompatCases) {
    INFO(c.name);
    ct::GuestTextureDesc desc = MakeDesc(c.format, c.width, c.height, c.tiled, c.endianness,
                                         c.layers, c.dimension);
    desc.packed_mips = c.packed_mips;
    desc.mip_max_level = c.mip_max_level;
    REQUIRE(GetLayout(desc).base.level_data_extent_bytes == c.guest_size);
    std::vector<u8> data = CompatBytes(c.guest_size, seed++);

    u64 id = ct::ComputeTextureId(desc, data);
    CHECK(ct::FormatTextureId(id) == c.id);
    REQUIRE(dumper.Dump(desc, data, id).status == ct::DumpStatus::kDumped);

    auto dds = ct::ReadWholeFile(folder.path / (std::string(c.id) + ".dds"));
    REQUIRE(dds);
    CHECK(dds->size() == c.dds_size);
    CHECK(ct::HashBytes(*dds) == c.dds_hash);
    auto png = ct::ReadWholeFile(folder.path / (std::string(c.id) + ".png"));
    REQUIRE(png);
    CHECK(png->size() == c.png_size);
    CHECK(ct::HashBytes(*png) == c.png_hash);
  }
}

TEST_CASE("The backport writes the same dump manifests as the main branch",
          "[gpu][custom_texture]") {
  TempFolder folder("rex_custom_texture_");
  ct::TextureDumper dumper({folder.path, true, 0});
  REQUIRE(dumper.Initialize() == 0u);
  const CompatCase& c = kCompatCases[2];
  ct::GuestTextureDesc desc =
      MakeDesc(c.format, c.width, c.height, c.tiled, c.endianness, c.layers, c.dimension);
  desc.packed_mips = c.packed_mips;
  desc.mip_max_level = c.mip_max_level;
  std::vector<u8> data = CompatBytes(c.guest_size, 3);
  u64 id = ct::ComputeTextureId(desc, data);
  REQUIRE(dumper.Dump(desc, data, id).status == ct::DumpStatus::kDumped);

  // The manifest main writes for this texture, verbatim.
  constexpr std::string_view kMainManifest =
      "version = 1\n"
      "\n"
      "[dump]\n"
      "array_size = 3\n"
      "cube = false\n"
      "data_hash = 'f446e19fab42e14f'\n"
      "data_size = 24724\n"
      "file = '3954a6dcdcb22e75.dds'\n"
      "format = 'BC3'\n"
      "height = 64\n"
      "mip_levels = 1\n"
      "preview = '3954a6dcdcb22e75.png'\n"
      "width = 128\n"
      "\n"
      "[texture]\n"
      "array_size = 3\n"
      "dimension = '2d'\n"
      "endianness = 1\n"
      "guest_format = 'k_DXT4_5'\n"
      "guest_mip_levels = 6\n"
      "height = 64\n"
      "id = '3954a6dcdcb22e75'\n"
      "id_version = 1\n"
      "packed_mips = true\n"
      "pitch = 4\n"
      "tiled = true\n"
      "width = 128\n";
  CHECK(ReadText(folder.path / "3954a6dcdcb22e75.toml") == kMainManifest);
}

TEST_CASE("Guest format names match the main branch table", "[gpu][custom_texture]") {
  // Names are written into manifests and packs; the backport keeps main's table.
  CHECK(std::string(ct::GetGuestFormatName(static_cast<u32>(TextureFormat::k_DXT4_5))) ==
        "k_DXT4_5");
  CHECK(std::string(ct::GetGuestFormatName(static_cast<u32>(TextureFormat::k_8_8_8_8))) ==
        "k_8_8_8_8");
  for (u32 i = 0; i < 64; ++i) {
    INFO(i);
    const auto* compat = xenos::FormatInfo::Get(i);
    const auto* base = rex::graphics::FormatInfo::Get(i);
    // Same block geometry as this base's own table, so layouts agree.
    CHECK(compat->block_width == base->block_width);
    CHECK(compat->block_height == base->block_height);
    CHECK(compat->bits_per_pixel == base->bits_per_pixel);
    CHECK(ct::ParseGuestFormatName(ct::GetGuestFormatName(i)) == i);
  }
}

// Additions of the backport: render thread timing and live diagnostics.

TEST_CASE("The manager measures hashing, dumping and replacement loads",
          "[gpu][custom_texture]") {
  TempFolder folder("rex_custom_texture_");
  std::filesystem::path dump_folder = folder.path / "dump";
  std::filesystem::path input_folder = folder.path / "input";
  std::filesystem::path pack_folder = folder.path / "pack";
  std::filesystem::create_directories(input_folder);
  ct::DumpManifest dump = DumpTexture(dump_folder, 8, 8, 12);
  WriteFile(input_folder / (ct::FormatTextureId(dump.id) + ".png"),
            ct::EncodePngRgba8(16, 16, MakeRgba(16, 16, 255)));
  ct::BuildOptions options;
  options.dump_directory = dump_folder;
  options.input_directory = input_folder;
  options.output_directory = pack_folder;
  REQUIRE(ct::BuildPack(options));

  ct::ManagerConfig config;
  config.dump_enabled = true;
  config.dump_directory = folder.path / "session_dump";
  config.replace_enabled = true;
  config.pack_directory = pack_folder;
  ct::CustomTextureManager manager(config);
  manager.Initialize();
  REQUIRE(manager.IsReplaceActive());
  manager.SetDeviceCapabilities(AllFormats(), 16384, 2048);

  ct::Stats before = manager.GetStats();
  CHECK(before.identify_time_ns_total == 0);
  CHECK(before.dump_time_ns_total == 0);
  CHECK(before.image_loads == 0);

  // A large texture, so its hash takes measurable time.
  auto big = MakeDesc(TextureFormat::k_8_8_8_8, 1024, 1024, false, kEndian8in32);
  std::vector<u8> big_data(GetLayout(big).base.level_data_extent_bytes, 0x5A);
  u64 big_id = manager.Identify(big, big_data);
  manager.Dump(big, big_data, big_id);
  auto image = manager.AcquireReplacement(dump.guest, dump.id);
  REQUIRE(image);

  ct::Stats after = manager.GetStats();
  CHECK(after.identify_time_ns_total > 0);
  CHECK(after.identify_time_ns_max > 0);
  CHECK(after.identify_time_ns_max <= after.identify_time_ns_total);
  CHECK(after.dump_time_ns_total > 0);
  CHECK(after.image_loads == 1);
  CHECK(after.image_load_time_ns_total > 0);
  CHECK(after.image_load_time_ns_max == after.image_load_time_ns_total);
  manager.ReleaseReplacement(image->GetExpectedDataSize());
}

TEST_CASE("Custom texture diagnostics can change while the manager runs",
          "[gpu][custom_texture]") {
  TempFolder folder("rex_custom_texture_");
  ct::ManagerConfig config;
  config.dump_enabled = true;
  config.dump_directory = folder.path / "dump";
  ct::CustomTextureManager manager(config);
  manager.Initialize();
  CHECK_FALSE(manager.config().diagnostics);
  manager.SetDiagnostics(true);
  CHECK(manager.config().diagnostics);
  manager.SetDiagnostics(false);
  CHECK_FALSE(manager.config().diagnostics);
}
