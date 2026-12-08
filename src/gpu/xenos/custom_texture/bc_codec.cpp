/**
 * @file        gpu/xenos/custom_texture/bc_codec.cpp
 *
 * @copyright   Copyright (c) 2026 Renan Marcel Paulino Leite
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "gpu/xenos/custom_texture/bc_codec.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>

namespace rex::gpu::custom_texture {

namespace {

constexpr std::array<u32, 16> kWeights4 = {0,  4,  9,  13, 17, 21, 26, 30,
                                           34, 38, 43, 47, 51, 55, 60, 64};

/** Fits a line through the points with the principal axis and returns its two extremes. */
template <size_t kDims>
void FitEndpoints(const float* points, size_t count, std::array<float, kDims>& end0,
                  std::array<float, kDims>& end1) {
  std::array<float, kDims> mean{};
  for (size_t i = 0; i < count; ++i) {
    for (size_t d = 0; d < kDims; ++d) {
      mean[d] += points[i * kDims + d];
    }
  }
  for (size_t d = 0; d < kDims; ++d) {
    mean[d] /= static_cast<float>(std::max<size_t>(count, 1));
  }
  float covariance[kDims][kDims] = {};
  for (size_t i = 0; i < count; ++i) {
    for (size_t a = 0; a < kDims; ++a) {
      for (size_t b = 0; b < kDims; ++b) {
        covariance[a][b] += (points[i * kDims + a] - mean[a]) * (points[i * kDims + b] - mean[b]);
      }
    }
  }
  std::array<float, kDims> axis;
  axis.fill(1.0f);
  for (int iteration = 0; iteration < 8; ++iteration) {
    std::array<float, kDims> next{};
    float length = 0.0f;
    for (size_t a = 0; a < kDims; ++a) {
      for (size_t b = 0; b < kDims; ++b) {
        next[a] += covariance[a][b] * axis[b];
      }
      length = std::max(length, std::abs(next[a]));
    }
    if (length <= 1e-12f) {
      break;
    }
    for (size_t a = 0; a < kDims; ++a) {
      axis[a] = next[a] / length;
    }
  }
  float min_t = std::numeric_limits<float>::max();
  float max_t = std::numeric_limits<float>::lowest();
  float axis_length_sq = 0.0f;
  for (size_t d = 0; d < kDims; ++d) {
    axis_length_sq += axis[d] * axis[d];
  }
  for (size_t i = 0; i < count; ++i) {
    float t = 0.0f;
    for (size_t d = 0; d < kDims; ++d) {
      t += (points[i * kDims + d] - mean[d]) * axis[d];
    }
    t /= std::max(axis_length_sq, 1e-12f);
    min_t = std::min(min_t, t);
    max_t = std::max(max_t, t);
  }
  if (count == 0) {
    min_t = max_t = 0.0f;
  }
  for (size_t d = 0; d < kDims; ++d) {
    end0[d] = mean[d] + axis[d] * max_t;
    end1[d] = mean[d] + axis[d] * min_t;
  }
}

u16 To565(const std::array<float, 3>& color) {
  auto quantize = [](float value, u32 max) {
    return static_cast<u32>(std::clamp(std::lround(value / 255.0f * static_cast<float>(max)), 0l,
                                       static_cast<long>(max)));
  };
  return static_cast<u16>((quantize(color[0], 31) << 11) | (quantize(color[1], 63) << 5) |
                          quantize(color[2], 31));
}

std::array<u32, 3> From565(u16 color) {
  u32 r = (color >> 11) & 31, g = (color >> 5) & 63, b = color & 31;
  return {(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)};
}

void WriteU16(u8* out, u16 value) {
  out[0] = static_cast<u8>(value);
  out[1] = static_cast<u8>(value >> 8);
}

u16 ReadU16(const u8* in) {
  return static_cast<u16>(in[0] | (in[1] << 8));
}

/** Encodes the BC1 color part. Four color mode only when punch_through is false. */
void EncodeColorBlock(const BlockRgba8& texels, u8* out, bool punch_through) {
  float points[16 * 3];
  size_t count = 0;
  for (size_t i = 0; i < 16; ++i) {
    if (punch_through && texels[i * 4 + 3] < 128) {
      continue;
    }
    for (size_t c = 0; c < 3; ++c) {
      points[count * 3 + c] = texels[i * 4 + c];
    }
    ++count;
  }
  if (count == 0) {
    // Fully transparent: three color mode with every index transparent.
    WriteU16(out, 0);
    WriteU16(out + 2, 0);
    std::memset(out + 4, 0xFF, 4);
    return;
  }
  std::array<float, 3> end0, end1;
  FitEndpoints<3>(points, count, end0, end1);
  u16 c0 = To565(end0), c1 = To565(end1);
  bool three_color = punch_through && count < 16;
  if (three_color ? c0 > c1 : c0 < c1) {
    std::swap(c0, c1);
  }
  std::array<std::array<u32, 3>, 4> palette;
  palette[0] = From565(c0);
  palette[1] = From565(c1);
  u32 palette_size;
  if (!three_color && c0 > c1) {
    for (size_t c = 0; c < 3; ++c) {
      palette[2][c] = (2 * palette[0][c] + palette[1][c]) / 3;
      palette[3][c] = (palette[0][c] + 2 * palette[1][c]) / 3;
    }
    palette_size = 4;
  } else {
    for (size_t c = 0; c < 3; ++c) {
      palette[2][c] = (palette[0][c] + palette[1][c]) / 2;
    }
    palette_size = 3;
  }
  u32 indices = 0;
  for (size_t i = 0; i < 16; ++i) {
    u32 best = 0;
    if (three_color && texels[i * 4 + 3] < 128) {
      best = 3;
    } else {
      u32 best_error = std::numeric_limits<u32>::max();
      for (u32 p = 0; p < palette_size; ++p) {
        u32 error = 0;
        for (size_t c = 0; c < 3; ++c) {
          int delta = static_cast<int>(texels[i * 4 + c]) - static_cast<int>(palette[p][c]);
          error += static_cast<u32>(delta * delta);
        }
        if (error < best_error) {
          best_error = error;
          best = p;
        }
      }
    }
    indices |= best << (2 * i);
  }
  WriteU16(out, c0);
  WriteU16(out + 2, c1);
  for (size_t i = 0; i < 4; ++i) {
    out[4 + i] = static_cast<u8>(indices >> (8 * i));
  }
}

void DecodeColorBlock(const u8* in, BlockRgba8& texels, bool bc1_mode) {
  u16 c0 = ReadU16(in), c1 = ReadU16(in + 2);
  std::array<std::array<u32, 4>, 4> palette;
  auto rgb0 = From565(c0), rgb1 = From565(c1);
  for (size_t c = 0; c < 3; ++c) {
    palette[0][c] = rgb0[c];
    palette[1][c] = rgb1[c];
  }
  palette[0][3] = palette[1][3] = palette[2][3] = palette[3][3] = 255;
  if (!bc1_mode || c0 > c1) {
    for (size_t c = 0; c < 3; ++c) {
      palette[2][c] = (2 * rgb0[c] + rgb1[c]) / 3;
      palette[3][c] = (rgb0[c] + 2 * rgb1[c]) / 3;
    }
  } else {
    for (size_t c = 0; c < 3; ++c) {
      palette[2][c] = (rgb0[c] + rgb1[c]) / 2;
      palette[3][c] = 0;
    }
    palette[3][3] = 0;
  }
  u32 indices = static_cast<u32>(in[4]) | (static_cast<u32>(in[5]) << 8) |
                (static_cast<u32>(in[6]) << 16) | (static_cast<u32>(in[7]) << 24);
  for (size_t i = 0; i < 16; ++i) {
    const auto& color = palette[(indices >> (2 * i)) & 3];
    for (size_t c = 0; c < 4; ++c) {
      texels[i * 4 + c] = static_cast<u8>(color[c]);
    }
  }
}

/** LSB first bit writer and reader over a 16 byte block. */
class BitWriter {
 public:
  explicit BitWriter(u8* out) : out_(out) { std::memset(out_, 0, 16); }
  void Write(u32 value, u32 bits) {
    for (u32 i = 0; i < bits; ++i, ++position_) {
      if ((value >> i) & 1) {
        out_[position_ >> 3] |= static_cast<u8>(1u << (position_ & 7));
      }
    }
  }
  u32 position() const { return position_; }

 private:
  u8* out_;
  u32 position_ = 0;
};

class BitReader {
 public:
  explicit BitReader(const u8* in) : in_(in) {}
  u32 Read(u32 bits) {
    u32 value = 0;
    for (u32 i = 0; i < bits; ++i, ++position_) {
      value |= static_cast<u32>((in_[position_ >> 3] >> (position_ & 7)) & 1) << i;
    }
    return value;
  }

 private:
  const u8* in_;
  u32 position_ = 0;
};

u32 Interpolate(u32 a, u32 b, u32 weight) {
  return ((64 - weight) * a + weight * b + 32) >> 6;
}

u32 Bc6hUnquantize(u32 x) {
  if (x == 0) {
    return 0;
  }
  if (x == 1023) {
    return 0xFFFF;
  }
  return ((x << 16) + 0x8000) >> 10;
}

}  // namespace

u16 FloatToHalf(float value) {
  u32 bits = std::bit_cast<u32>(value);
  u32 sign = (bits >> 16) & 0x8000;
  i32 exponent = static_cast<i32>((bits >> 23) & 0xFF) - 127 + 15;
  u32 mantissa = bits & 0x7FFFFF;
  if (((bits >> 23) & 0xFF) == 0xFF) {
    return static_cast<u16>(sign | 0x7C00 | (mantissa ? 0x200 : 0));
  }
  if (exponent >= 31) {
    return static_cast<u16>(sign | 0x7C00);
  }
  if (exponent <= 0) {
    if (exponent < -10) {
      return static_cast<u16>(sign);
    }
    mantissa |= 0x800000;
    u32 shift = static_cast<u32>(14 - exponent);
    u32 half_mantissa = mantissa >> shift;
    u32 remainder = mantissa & ((1u << shift) - 1);
    u32 halfway = 1u << (shift - 1);
    if (remainder > halfway || (remainder == halfway && (half_mantissa & 1))) {
      ++half_mantissa;
    }
    return static_cast<u16>(sign | half_mantissa);
  }
  u32 half = sign | (static_cast<u32>(exponent) << 10) | (mantissa >> 13);
  u32 remainder = mantissa & 0x1FFF;
  if (remainder > 0x1000 || (remainder == 0x1000 && (half & 1))) {
    ++half;
  }
  return static_cast<u16>(half);
}

float HalfToFloat(u16 half) {
  u32 sign = static_cast<u32>(half & 0x8000) << 16;
  u32 exponent = (half >> 10) & 0x1F;
  u32 mantissa = half & 0x3FF;
  u32 bits;
  if (exponent == 0) {
    if (mantissa == 0) {
      bits = sign;
    } else {
      float value = std::ldexp(static_cast<float>(mantissa), -24);
      return sign ? -value : value;
    }
  } else if (exponent == 31) {
    bits = sign | 0x7F800000 | (mantissa << 13);
  } else {
    bits = sign | ((exponent - 15 + 127) << 23) | (mantissa << 13);
  }
  return std::bit_cast<float>(bits);
}

void EncodeBlockBC1(const BlockRgba8& texels, u8* out, bool allow_punch_through_alpha) {
  EncodeColorBlock(texels, out, allow_punch_through_alpha);
}

void EncodeBlockBC2(const BlockRgba8& texels, u8* out) {
  for (size_t i = 0; i < 8; ++i) {
    u32 a0 = (texels[(2 * i) * 4 + 3] * 15u + 127u) / 255u;
    u32 a1 = (texels[(2 * i + 1) * 4 + 3] * 15u + 127u) / 255u;
    out[i] = static_cast<u8>(a0 | (a1 << 4));
  }
  EncodeColorBlock(texels, out + 8, false);
}

void EncodeBlockBC4(const BlockRgba8& texels, u8* out, u32 component) {
  u32 min_value = 255, max_value = 0;
  for (size_t i = 0; i < 16; ++i) {
    u32 value = texels[i * 4 + component];
    min_value = std::min(min_value, value);
    max_value = std::max(max_value, value);
  }
  out[0] = static_cast<u8>(max_value);
  out[1] = static_cast<u8>(min_value);
  u64 indices = 0;
  if (max_value != min_value) {
    std::array<u32, 8> palette;
    palette[0] = max_value;
    palette[1] = min_value;
    for (u32 p = 2; p < 8; ++p) {
      palette[p] = ((8 - p) * max_value + (p - 1) * min_value) / 7;
    }
    for (size_t i = 0; i < 16; ++i) {
      u32 value = texels[i * 4 + component];
      u32 best = 0, best_error = std::numeric_limits<u32>::max();
      for (u32 p = 0; p < 8; ++p) {
        u32 error = value > palette[p] ? value - palette[p] : palette[p] - value;
        if (error < best_error) {
          best_error = error;
          best = p;
        }
      }
      indices |= static_cast<u64>(best) << (3 * i);
    }
  }
  for (size_t i = 0; i < 6; ++i) {
    out[2 + i] = static_cast<u8>(indices >> (8 * i));
  }
}

void EncodeBlockBC3(const BlockRgba8& texels, u8* out) {
  EncodeBlockBC4(texels, out, 3);
  EncodeColorBlock(texels, out + 8, false);
}

void EncodeBlockBC5(const BlockRgba8& texels, u8* out) {
  EncodeBlockBC4(texels, out, 0);
  EncodeBlockBC4(texels, out + 8, 1);
}

void EncodeBlockBC7(const BlockRgba8& texels, u8* out) {
  float points[16 * 4];
  for (size_t i = 0; i < 64; ++i) {
    points[i] = texels[i];
  }
  std::array<float, 4> end0, end1;
  FitEndpoints<4>(points, 16, end0, end1);

  std::array<u32, 4> best_q0{}, best_q1{};
  std::array<u32, 16> best_indices{};
  u32 best_p0 = 0, best_p1 = 0;
  u64 best_error = std::numeric_limits<u64>::max();
  for (u32 p0 = 0; p0 < 2; ++p0) {
    for (u32 p1 = 0; p1 < 2; ++p1) {
      std::array<u32, 4> q0, q1, e0, e1;
      for (size_t c = 0; c < 4; ++c) {
        q0[c] = static_cast<u32>(
            std::clamp(std::lround((end0[c] - static_cast<float>(p0)) / 2.0f), 0l, 127l));
        q1[c] = static_cast<u32>(
            std::clamp(std::lround((end1[c] - static_cast<float>(p1)) / 2.0f), 0l, 127l));
        e0[c] = (q0[c] << 1) | p0;
        e1[c] = (q1[c] << 1) | p1;
      }
      std::array<std::array<u32, 4>, 16> palette;
      for (u32 w = 0; w < 16; ++w) {
        for (size_t c = 0; c < 4; ++c) {
          palette[w][c] = Interpolate(e0[c], e1[c], kWeights4[w]);
        }
      }
      std::array<u32, 16> indices;
      u64 total_error = 0;
      for (size_t i = 0; i < 16; ++i) {
        u32 best = 0, best_texel_error = std::numeric_limits<u32>::max();
        for (u32 w = 0; w < 16; ++w) {
          u32 error = 0;
          for (size_t c = 0; c < 4; ++c) {
            int delta = static_cast<int>(texels[i * 4 + c]) - static_cast<int>(palette[w][c]);
            error += static_cast<u32>(delta * delta);
          }
          if (error < best_texel_error) {
            best_texel_error = error;
            best = w;
          }
        }
        indices[i] = best;
        total_error += best_texel_error;
      }
      if (total_error < best_error) {
        best_error = total_error;
        best_q0 = q0;
        best_q1 = q1;
        best_p0 = p0;
        best_p1 = p1;
        best_indices = indices;
      }
    }
  }
  // The anchor index has an implicit 0 most significant bit.
  if (best_indices[0] >= 8) {
    std::swap(best_q0, best_q1);
    std::swap(best_p0, best_p1);
    for (u32& index : best_indices) {
      index = 15 - index;
    }
  }
  BitWriter writer(out);
  writer.Write(1u << 6, 7);
  for (size_t c = 0; c < 4; ++c) {
    writer.Write(best_q0[c], 7);
    writer.Write(best_q1[c], 7);
  }
  writer.Write(best_p0, 1);
  writer.Write(best_p1, 1);
  for (size_t i = 0; i < 16; ++i) {
    writer.Write(best_indices[i], i == 0 ? 3 : 4);
  }
}

void EncodeBlockBC6H(const BlockRgbaF& texels, u8* out) {
  // Endpoints and interpolation work on the unquantized 16 bit values, which map linearly to half
  // float bits through the final (x * 31) >> 6 scale.
  std::array<u32, 48> halves;
  float points[16 * 3];
  for (size_t i = 0; i < 16; ++i) {
    for (size_t c = 0; c < 3; ++c) {
      float value = texels[i * 4 + c];
      if (!(value > 0.0f)) {
        value = 0.0f;
      }
      u32 half = std::min<u32>(FloatToHalf(std::min(value, 65504.0f)), 0x7BFF);
      halves[i * 3 + c] = half;
      points[i * 3 + c] = static_cast<float>(half) * 64.0f / 31.0f;
    }
  }
  std::array<float, 3> end0, end1;
  FitEndpoints<3>(points, 16, end0, end1);
  std::array<u32, 3> q0, q1;
  for (size_t c = 0; c < 3; ++c) {
    q0[c] = static_cast<u32>(std::clamp(std::lround(end0[c] / 64.0f), 0l, 1023l));
    q1[c] = static_cast<u32>(std::clamp(std::lround(end1[c] / 64.0f), 0l, 1023l));
  }
  std::array<std::array<u32, 3>, 16> palette;
  for (u32 w = 0; w < 16; ++w) {
    for (size_t c = 0; c < 3; ++c) {
      palette[w][c] =
          (Interpolate(Bc6hUnquantize(q0[c]), Bc6hUnquantize(q1[c]), kWeights4[w]) * 31) >> 6;
    }
  }
  std::array<u32, 16> indices;
  for (size_t i = 0; i < 16; ++i) {
    u64 best_error = std::numeric_limits<u64>::max();
    for (u32 w = 0; w < 16; ++w) {
      u64 error = 0;
      for (size_t c = 0; c < 3; ++c) {
        i64 delta = static_cast<i64>(halves[i * 3 + c]) - static_cast<i64>(palette[w][c]);
        error += static_cast<u64>(delta * delta);
      }
      if (error < best_error) {
        best_error = error;
        indices[i] = w;
      }
    }
  }
  if (indices[0] >= 8) {
    std::swap(q0, q1);
    for (u32& index : indices) {
      index = 15 - index;
    }
  }
  BitWriter writer(out);
  writer.Write(0x03, 5);
  for (size_t c = 0; c < 3; ++c) {
    writer.Write(q0[c], 10);
  }
  for (size_t c = 0; c < 3; ++c) {
    writer.Write(q1[c], 10);
  }
  for (size_t i = 0; i < 16; ++i) {
    writer.Write(indices[i], i == 0 ? 3 : 4);
  }
}

void DecodeBlockBC1(const u8* in, BlockRgba8& texels, bool bc1_mode) {
  DecodeColorBlock(in, texels, bc1_mode);
}

void DecodeBlockBC2(const u8* in, BlockRgba8& texels) {
  DecodeColorBlock(in + 8, texels, false);
  for (size_t i = 0; i < 16; ++i) {
    u32 alpha = (in[i / 2] >> (4 * (i & 1))) & 0xF;
    texels[i * 4 + 3] = static_cast<u8>(alpha * 17);
  }
}

void DecodeBlockBC4(const u8* in, BlockRgba8& texels, u32 component) {
  u32 a0 = in[0], a1 = in[1];
  std::array<u32, 8> palette;
  palette[0] = a0;
  palette[1] = a1;
  if (a0 > a1) {
    for (u32 p = 2; p < 8; ++p) {
      palette[p] = ((8 - p) * a0 + (p - 1) * a1) / 7;
    }
  } else {
    for (u32 p = 2; p < 6; ++p) {
      palette[p] = ((6 - p) * a0 + (p - 1) * a1) / 5;
    }
    palette[6] = 0;
    palette[7] = 255;
  }
  u64 indices = 0;
  for (size_t i = 0; i < 6; ++i) {
    indices |= static_cast<u64>(in[2 + i]) << (8 * i);
  }
  for (size_t i = 0; i < 16; ++i) {
    texels[i * 4 + component] = static_cast<u8>(palette[(indices >> (3 * i)) & 7]);
  }
}

void DecodeBlockBC3(const u8* in, BlockRgba8& texels) {
  DecodeColorBlock(in + 8, texels, false);
  DecodeBlockBC4(in, texels, 3);
}

void DecodeBlockBC5(const u8* in, BlockRgba8& texels) {
  for (size_t i = 0; i < 16; ++i) {
    texels[i * 4 + 2] = 0;
    texels[i * 4 + 3] = 255;
  }
  DecodeBlockBC4(in, texels, 0);
  DecodeBlockBC4(in + 8, texels, 1);
}

bool DecodeBlockBC7Mode6(const u8* in, BlockRgba8& texels) {
  if ((in[0] & 0x7F) != 0x40) {
    return false;
  }
  BitReader reader(in);
  reader.Read(7);
  std::array<u32, 4> e0, e1;
  for (size_t c = 0; c < 4; ++c) {
    e0[c] = reader.Read(7) << 1;
    e1[c] = reader.Read(7) << 1;
  }
  u32 p0 = reader.Read(1), p1 = reader.Read(1);
  for (size_t c = 0; c < 4; ++c) {
    e0[c] |= p0;
    e1[c] |= p1;
  }
  for (size_t i = 0; i < 16; ++i) {
    u32 index = reader.Read(i == 0 ? 3 : 4);
    for (size_t c = 0; c < 4; ++c) {
      texels[i * 4 + c] = static_cast<u8>(Interpolate(e0[c], e1[c], kWeights4[index]));
    }
  }
  return true;
}

bool DecodeBlockBC6HMode11(const u8* in, BlockRgbaF& texels) {
  BitReader reader(in);
  if (reader.Read(5) != 0x03) {
    return false;
  }
  std::array<u32, 3> e0, e1;
  for (size_t c = 0; c < 3; ++c) {
    e0[c] = Bc6hUnquantize(reader.Read(10));
  }
  for (size_t c = 0; c < 3; ++c) {
    e1[c] = Bc6hUnquantize(reader.Read(10));
  }
  for (size_t i = 0; i < 16; ++i) {
    u32 index = reader.Read(i == 0 ? 3 : 4);
    for (size_t c = 0; c < 3; ++c) {
      u32 half = (Interpolate(e0[c], e1[c], kWeights4[index]) * 31) >> 6;
      texels[i * 4 + c] = HalfToFloat(static_cast<u16>(half));
    }
    texels[i * 4 + 3] = 1.0f;
  }
  return true;
}

std::expected<std::vector<u8>, std::string> EncodeLevel(Format format, u32 width, u32 height,
                                                        std::span<const u8> rgba8,
                                                        std::span<const float> rgba_float) {
  if (!IsPackFormat(format)) {
    return std::unexpected(
        std::format("{} is not a block compressed format", GetFormatName(format)));
  }
  bool hdr = format == Format::kBC6H;
  size_t texel_count = static_cast<size_t>(width) * height;
  if (hdr ? rgba_float.size() < texel_count * 4 : rgba8.size() < texel_count * 4) {
    return std::unexpected("source image is smaller than its size");
  }
  const FormatInfo& info = GetFormatInfo(format);
  u32 blocks_x = (width + 3) / 4, blocks_y = (height + 3) / 4;
  std::vector<u8> out(static_cast<size_t>(blocks_x) * blocks_y * info.bytes_per_block);
  BlockRgba8 block8;
  BlockRgbaF blockf;
  for (u32 by = 0; by < blocks_y; ++by) {
    for (u32 bx = 0; bx < blocks_x; ++bx) {
      for (u32 i = 0; i < 16; ++i) {
        u32 x = std::min(bx * 4 + (i & 3), width - 1);
        u32 y = std::min(by * 4 + (i >> 2), height - 1);
        size_t source = (static_cast<size_t>(y) * width + x) * 4;
        for (u32 c = 0; c < 4; ++c) {
          if (hdr) {
            blockf[i * 4 + c] = rgba_float[source + c];
          } else {
            block8[i * 4 + c] = rgba8[source + c];
          }
        }
      }
      u8* destination =
          out.data() + (static_cast<size_t>(by) * blocks_x + bx) * info.bytes_per_block;
      switch (format) {
        case Format::kBC1:
          EncodeBlockBC1(block8, destination, true);
          break;
        case Format::kBC2:
          EncodeBlockBC2(block8, destination);
          break;
        case Format::kBC3:
          EncodeBlockBC3(block8, destination);
          break;
        case Format::kBC4:
          EncodeBlockBC4(block8, destination, 0);
          break;
        case Format::kBC5:
          EncodeBlockBC5(block8, destination);
          break;
        case Format::kBC6H:
          EncodeBlockBC6H(blockf, destination);
          break;
        case Format::kBC7:
          EncodeBlockBC7(block8, destination);
          break;
        default:
          break;
      }
    }
  }
  return out;
}

std::expected<std::vector<u8>, std::string> DecodeLevelToRgba8(Format format, u32 width, u32 height,
                                                               std::span<const u8> data) {
  if (data.size() < GetLevelSize(format, width, height)) {
    return std::unexpected("level data is truncated");
  }
  size_t texel_count = static_cast<size_t>(width) * height;
  std::vector<u8> out(texel_count * 4);
  const FormatInfo& info = GetFormatInfo(format);
  if (!info.compressed) {
    for (size_t i = 0; i < texel_count; ++i) {
      u8* texel = out.data() + i * 4;
      switch (format) {
        case Format::kR8Unorm:
          texel[0] = data[i];
          texel[1] = texel[2] = 0;
          texel[3] = 255;
          break;
        case Format::kR8G8Unorm:
          texel[0] = data[i * 2];
          texel[1] = data[i * 2 + 1];
          texel[2] = 0;
          texel[3] = 255;
          break;
        case Format::kR8G8B8A8Unorm:
          std::memcpy(texel, data.data() + i * 4, 4);
          break;
        default:
          return std::unexpected(std::format("{} has no 8 bit preview", GetFormatName(format)));
      }
    }
    return out;
  }
  u32 blocks_x = (width + 3) / 4, blocks_y = (height + 3) / 4;
  BlockRgba8 block;
  for (u32 by = 0; by < blocks_y; ++by) {
    for (u32 bx = 0; bx < blocks_x; ++bx) {
      const u8* source =
          data.data() + (static_cast<size_t>(by) * blocks_x + bx) * info.bytes_per_block;
      block.fill(0);
      switch (format) {
        case Format::kBC1:
          DecodeBlockBC1(source, block, true);
          break;
        case Format::kBC2:
          DecodeBlockBC2(source, block);
          break;
        case Format::kBC3:
          DecodeBlockBC3(source, block);
          break;
        case Format::kBC4:
          for (size_t i = 0; i < 16; ++i) {
            block[i * 4 + 3] = 255;
          }
          DecodeBlockBC4(source, block, 0);
          break;
        case Format::kBC5:
          DecodeBlockBC5(source, block);
          break;
        case Format::kBC7:
          if (!DecodeBlockBC7Mode6(source, block)) {
            return std::unexpected("only BC7 mode 6 blocks can be previewed");
          }
          break;
        default:
          return std::unexpected(std::format("{} has no 8 bit preview", GetFormatName(format)));
      }
      for (u32 i = 0; i < 16; ++i) {
        u32 x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
        if (x < width && y < height) {
          std::memcpy(out.data() + (static_cast<size_t>(y) * width + x) * 4, block.data() + i * 4,
                      4);
        }
      }
    }
  }
  return out;
}

}  // namespace rex::gpu::custom_texture
