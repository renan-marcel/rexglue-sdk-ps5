/**
 * @file        gpu/xenos/custom_texture/file_io.cpp
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "gpu/xenos/custom_texture/file_io.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <format>
#include <fstream>
#include <system_error>
#include <thread>

#include <xxhash.h>

#include "gpu/xenos/custom_texture/texture_id.h"

namespace rex::gpu::custom_texture {

namespace {

std::string MakeTempSuffix() {
  static std::atomic<u64> counter{0};
  u64 time = static_cast<u64>(std::chrono::steady_clock::now().time_since_epoch().count());
  u64 thread = std::hash<std::thread::id>{}(std::this_thread::get_id());
  return std::format(".{:x}{:x}{}", time ^ thread, counter.fetch_add(1), kTempFileSuffix);
}

u32 Crc32(std::span<const u8> data, u32 crc = 0) {
  static const std::array<u32, 256> table = [] {
    std::array<u32, 256> t;
    for (u32 n = 0; n < 256; ++n) {
      u32 c = n;
      for (int k = 0; k < 8; ++k) {
        c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      }
      t[n] = c;
    }
    return t;
  }();
  crc = ~crc;
  for (u8 byte : data) {
    crc = table[(crc ^ byte) & 0xFF] ^ (crc >> 8);
  }
  return ~crc;
}

void AppendU32BE(std::vector<u8>& out, u32 value) {
  for (int shift = 24; shift >= 0; shift -= 8) {
    out.push_back(static_cast<u8>(value >> shift));
  }
}

void AppendChunk(std::vector<u8>& out, const char* type, std::span<const u8> payload) {
  AppendU32BE(out, static_cast<u32>(payload.size()));
  size_t type_start = out.size();
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), payload.begin(), payload.end());
  AppendU32BE(out, Crc32(std::span<const u8>(out.data() + type_start, payload.size() + 4)));
}

}  // namespace

std::expected<std::vector<u8>, std::string> ReadWholeFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) {
    return std::unexpected(std::format("cannot open {}", path.string()));
  }
  std::streamoff size = file.tellg();
  if (size < 0) {
    return std::unexpected(std::format("cannot read the size of {}", path.string()));
  }
  std::vector<u8> data(static_cast<size_t>(size));
  file.seekg(0);
  if (size && !file.read(reinterpret_cast<char*>(data.data()), size)) {
    return std::unexpected(std::format("cannot read {}", path.string()));
  }
  return data;
}

std::expected<void, std::string> WriteFileAtomic(const std::filesystem::path& path,
                                                 std::span<const u8> data) {
  std::filesystem::path temp_path = path;
  temp_path += MakeTempSuffix();
  {
    std::ofstream file(temp_path, std::ios::binary | std::ios::trunc);
    if (!file) {
      return std::unexpected(std::format("cannot create {}", temp_path.string()));
    }
    if (!data.empty()) {
      file.write(reinterpret_cast<const char*>(data.data()),
                 static_cast<std::streamsize>(data.size()));
    }
    file.flush();
    if (!file) {
      file.close();
      std::error_code ignored;
      std::filesystem::remove(temp_path, ignored);
      return std::unexpected(std::format("cannot write {}", temp_path.string()));
    }
  }
  std::error_code error;
  std::filesystem::rename(temp_path, path, error);
  if (error) {
    std::error_code ignored;
    std::filesystem::remove(temp_path, ignored);
    return std::unexpected(std::format("cannot rename {} to {}: {}", temp_path.string(),
                                       path.string(), error.message()));
  }
  return {};
}

std::expected<void, std::string> WriteFileAtomic(const std::filesystem::path& path,
                                                 std::string_view text) {
  return WriteFileAtomic(
      path, std::span<const u8>(reinterpret_cast<const u8*>(text.data()), text.size()));
}

u32 RemoveStaleTempFiles(const std::filesystem::path& directory) {
  u32 removed = 0;
  std::error_code error;
  for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end;
       it.increment(error)) {
    const std::filesystem::path& entry = it->path();
    std::string name = entry.filename().string();
    if (name.size() > kTempFileSuffix.size() && name.ends_with(kTempFileSuffix)) {
      std::error_code ignored;
      if (std::filesystem::remove(entry, ignored)) {
        ++removed;
      }
    }
  }
  return removed;
}

std::string HashBytes(std::span<const u8> data) {
  return FormatTextureId(XXH3_64bits(data.data(), data.size()));
}

std::vector<u8> EncodePngRgba8(u32 width, u32 height, std::span<const u8> rgba) {
  std::vector<u8> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  std::vector<u8> header;
  AppendU32BE(header, width);
  AppendU32BE(header, height);
  header.insert(header.end(), {8, 6, 0, 0, 0});  // 8 bit RGBA, no interlace.
  AppendChunk(out, "IHDR", header);

  // Raw scanlines, each with filter type 0.
  size_t row_size = static_cast<size_t>(width) * 4;
  std::vector<u8> raw;
  raw.reserve((row_size + 1) * height);
  for (u32 y = 0; y < height; ++y) {
    raw.push_back(0);
    raw.insert(raw.end(), rgba.begin() + static_cast<std::ptrdiff_t>(y * row_size),
               rgba.begin() + static_cast<std::ptrdiff_t>((y + 1) * row_size));
  }
  // zlib stream of stored blocks.
  std::vector<u8> z = {0x78, 0x01};
  size_t offset = 0;
  do {
    size_t length = std::min<size_t>(raw.size() - offset, 65535);
    bool last = offset + length == raw.size();
    z.push_back(last ? 1 : 0);
    z.push_back(static_cast<u8>(length));
    z.push_back(static_cast<u8>(length >> 8));
    z.push_back(static_cast<u8>(~length));
    z.push_back(static_cast<u8>(~length >> 8));
    z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(offset),
             raw.begin() + static_cast<std::ptrdiff_t>(offset + length));
    offset += length;
  } while (offset < raw.size());
  u32 a = 1, b = 0;
  for (u8 byte : raw) {
    a = (a + byte) % 65521;
    b = (b + a) % 65521;
  }
  AppendU32BE(z, (b << 16) | a);
  AppendChunk(out, "IDAT", z);
  AppendChunk(out, "IEND", {});
  return out;
}

}  // namespace rex::gpu::custom_texture
