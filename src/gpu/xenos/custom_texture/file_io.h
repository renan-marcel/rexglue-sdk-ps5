/**
 * @file        gpu/xenos/custom_texture/file_io.h
 * @brief       Crash safe file writes and small image encoders for custom textures
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include <rex/types.h>

namespace rex::gpu::custom_texture {

/** Suffix of the temporary files WriteFileAtomic creates. They are never read as content. */
inline constexpr std::string_view kTempFileSuffix = ".rextmp";

std::expected<std::vector<u8>, std::string> ReadWholeFile(const std::filesystem::path& path);

/**
 * Writes to a temporary file in the same folder, then renames it over the destination, so an
 * interruption leaves either the previous file, or no file, never a partial one.
 */
std::expected<void, std::string> WriteFileAtomic(const std::filesystem::path& path,
                                                 std::span<const u8> data);
std::expected<void, std::string> WriteFileAtomic(const std::filesystem::path& path,
                                                 std::string_view text);

/** Removes temporary files an interrupted WriteFileAtomic left in a folder, returns the count. */
u32 RemoveStaleTempFiles(const std::filesystem::path& directory);

/** XXH3 64 of a byte range as 16 hex digits, the data_hash of manifests. */
std::string HashBytes(std::span<const u8> data);

/** Encodes an RGBA8 image as a PNG with stored, uncompressed deflate blocks. */
std::vector<u8> EncodePngRgba8(u32 width, u32 height, std::span<const u8> rgba);

}  // namespace rex::gpu::custom_texture
