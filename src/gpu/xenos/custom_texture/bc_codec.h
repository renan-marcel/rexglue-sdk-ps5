/**
 * @file        gpu/xenos/custom_texture/bc_codec.h
 * @brief       Reference BC1 to BC7 block encoders and decoders for the offline pack tool
 *
 * The encoders favour simplicity and determinism over quality: BC1 to BC5 use a principal axis
 * fit, BC7 uses mode 6 and BC6H mode 11 only. Higher quality packs can be produced by any
 * external encoder, the pack tool accepts already encoded DDS files and only validates them.
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include <rex/types.h>

#include "gpu/xenos/custom_texture/formats.h"

namespace rex::gpu::custom_texture {

/** 16 RGBA8 texels of a 4x4 block in row order. */
using BlockRgba8 = std::array<u8, 64>;
/** 16 RGBA float texels of a 4x4 block in row order. */
using BlockRgbaF = std::array<float, 64>;

void EncodeBlockBC1(const BlockRgba8& texels, u8* out, bool allow_punch_through_alpha);
void EncodeBlockBC2(const BlockRgba8& texels, u8* out);
void EncodeBlockBC3(const BlockRgba8& texels, u8* out);
/** Encodes the given component, 0 for red. */
void EncodeBlockBC4(const BlockRgba8& texels, u8* out, u32 component = 0);
void EncodeBlockBC5(const BlockRgba8& texels, u8* out);
void EncodeBlockBC7(const BlockRgba8& texels, u8* out);
/** Encodes RGB, negative values clamp to 0 and large values to the half float maximum. */
void EncodeBlockBC6H(const BlockRgbaF& texels, u8* out);

void DecodeBlockBC1(const u8* in, BlockRgba8& texels, bool bc1_mode = true);
void DecodeBlockBC2(const u8* in, BlockRgba8& texels);
void DecodeBlockBC3(const u8* in, BlockRgba8& texels);
void DecodeBlockBC4(const u8* in, BlockRgba8& texels, u32 component = 0);
void DecodeBlockBC5(const u8* in, BlockRgba8& texels);
/** Decodes mode 6 blocks, returns false for the other modes. */
bool DecodeBlockBC7Mode6(const u8* in, BlockRgba8& texels);
/** Decodes mode 11 blocks, returns false for the other modes. */
bool DecodeBlockBC6HMode11(const u8* in, BlockRgbaF& texels);

u16 FloatToHalf(float value);
float HalfToFloat(u16 half);

/**
 * Encodes one level into a block compressed format. LDR formats read rgba8, BC6H reads
 * rgba_float. Edge blocks of sizes that are not a multiple of 4 replicate the last texel.
 */
std::expected<std::vector<u8>, std::string> EncodeLevel(Format format, u32 width, u32 height,
                                                        std::span<const u8> rgba8,
                                                        std::span<const float> rgba_float);

/**
 * Decodes one level to RGBA8. Supports the uncompressed LDR formats, BC1 to BC5 and BC7 mode 6.
 * Missing components read as 0, alpha as 255.
 */
std::expected<std::vector<u8>, std::string> DecodeLevelToRgba8(Format format, u32 width, u32 height,
                                                               std::span<const u8> data);

}  // namespace rex::gpu::custom_texture
