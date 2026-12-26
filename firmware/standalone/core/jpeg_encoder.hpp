// SPDX-License-Identifier: MIT
// Baseline JPEG (4:2:2) from a YUYV camera picture. Written for this robot from
// ITU-T T.81: its Annex K tables and a plain separable cosine transform. Memory
// and arithmetic only.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace stackchan::standalone {
namespace jpeg {

struct Huffman {
  std::array<uint8_t, 16> counts;
  std::span<const uint8_t> values;
  uint8_t id;
};
inline constexpr std::array<uint8_t, 12> kDcValues{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
inline constexpr std::array<uint8_t, 162> kAcLumaValues{
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71,
    0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72,
    0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37,
    0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83,
    0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3,
    0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
    0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};
// One pair of tables for brightness and colour: a little larger, half the code.
inline constexpr Huffman kDc{{0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0}, kDcValues, 0x00};
inline constexpr Huffman kAc{{0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d}, kAcLumaValues, 0x10};

inline constexpr std::array<uint8_t, 64> kZigzag{
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
inline constexpr std::array<uint8_t, 64> kLuma{
    16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,  14, 13, 16, 24, 40,  57,
    69, 56, 14, 17, 22,  29,  51,  87,  80, 62, 18, 22, 37,  56,  68,  109, 103, 77, 24, 35, 55, 64,
    81, 104, 113, 92, 49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
inline constexpr std::array<uint8_t, 64> kChroma{
    17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99};

class Encoder {
 public:
  Encoder(unsigned quality, std::vector<uint8_t>& out) : out_(out) {
    const unsigned scale = quality < 50 ? 5000 / quality : 200 - 2 * quality;
    for (std::size_t i = 0; i < 64; ++i) {
      luma_[i] = scaled(kLuma[i], scale);
      chroma_[i] = scaled(kChroma[i], scale);
    }
    codes(kDc, dc_);
    codes(kAc, ac_);
    for (std::size_t u = 0; u < 8; ++u)
      for (std::size_t x = 0; x < 8; ++x)
        cosine_[u][x] = (u ? 0.5F : 0.35355339F) *
                        std::cos(static_cast<float>((2 * x + 1) * u) * 3.14159265F / 16.0F);
  }

  bool encode(std::span<const uint8_t> yuyv, unsigned width, unsigned height) {
    if (!width || !height || width % 16 || height % 8 || width > 1600 || height > 1200 ||
        yuyv.size() != std::size_t{width} * height * 2) return false;
    headers(width, height);
    int dc_y = 0, dc_u = 0, dc_v = 0;
    std::array<float, 64> block{};
    for (unsigned top = 0; top < height; top += 8)
      for (unsigned left = 0; left < width; left += 16) {
        const auto at = [&](unsigned x, unsigned y, unsigned byte) { // x in pairs of pixels.
          return static_cast<float>(yuyv[(std::size_t{top + y} * width + left) * 2 + x * 4 + byte]) - 128.0F;
        };
        for (unsigned half = 0; half < 2; ++half) {
          for (unsigned y = 0; y < 8; ++y)
            for (unsigned x = 0; x < 8; ++x) block[y * 8 + x] = at(half * 4 + x / 2, y, x % 2 ? 2 : 0);
          write_block(block, luma_, dc_y);
        }
        for (unsigned y = 0; y < 8; ++y)
          for (unsigned x = 0; x < 8; ++x) block[y * 8 + x] = at(x, y, 1);
        write_block(block, chroma_, dc_u);
        for (unsigned y = 0; y < 8; ++y)
          for (unsigned x = 0; x < 8; ++x) block[y * 8 + x] = at(x, y, 3);
        write_block(block, chroma_, dc_v);
      }
    if (bits_) put_bits((1U << (8 - bits_)) - 1, 8 - bits_); // Fill the last byte with ones.
    out_.insert(out_.end(), {0xff, 0xd9});
    return true;
  }

 private:
  struct Code { uint16_t bits = 0; uint8_t length = 0; };

  static uint8_t scaled(unsigned value, unsigned scale) {
    return static_cast<uint8_t>(std::clamp((value * scale + 50) / 100, 1U, 255U));
  }
  static void codes(const Huffman& table, std::array<Code, 256>& out) {
    uint16_t code = 0;
    std::size_t next = 0;
    for (std::size_t length = 1; length <= 16; ++length, code = static_cast<uint16_t>(code << 1))
      for (unsigned i = 0; i < table.counts[length - 1]; ++i)
        out[table.values[next++]] = {code++, static_cast<uint8_t>(length)};
  }
  void word(std::size_t value) {
    out_.push_back(static_cast<uint8_t>(value >> 8));
    out_.push_back(static_cast<uint8_t>(value));
  }
  void headers(unsigned width, unsigned height) {
    out_.insert(out_.end(), {0xff, 0xd8, 0xff, 0xe0, 0, 16, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0});
    for (uint8_t id = 0; id < 2; ++id) {
      out_.insert(out_.end(), {0xff, 0xdb, 0, 67, id});
      for (const auto place : kZigzag) out_.push_back((id ? chroma_ : luma_)[place]);
    }
    out_.insert(out_.end(), {0xff, 0xc0, 0, 17, 8});
    word(height);
    word(width);
    out_.insert(out_.end(), {3, 1, 0x21, 0, 2, 0x11, 1, 3, 0x11, 1});
    for (const auto* table : {&kDc, &kAc}) {
      out_.insert(out_.end(), {0xff, 0xc4});
      word(19 + table->values.size());
      out_.push_back(table->id);
      out_.insert(out_.end(), table->counts.begin(), table->counts.end());
      out_.insert(out_.end(), table->values.begin(), table->values.end());
    }
    out_.insert(out_.end(), {0xff, 0xda, 0, 12, 3, 1, 0, 2, 0, 3, 0, 0, 63, 0});
  }
  void put_bits(uint32_t value, unsigned length) {
    pending_ = pending_ << length | value;
    for (bits_ += length; bits_ >= 8; bits_ -= 8) {
      const auto byte = static_cast<uint8_t>(pending_ >> (bits_ - 8));
      out_.push_back(byte);
      if (byte == 0xff) out_.push_back(0);
    }
    pending_ &= (1U << bits_) - 1;
  }
  static unsigned size_of(int value) {
    unsigned size = 0;
    for (auto left = static_cast<unsigned>(value < 0 ? -value : value); left; left >>= 1) ++size;
    return size;
  }
  void put_value(int value, unsigned size) {
    if (size) put_bits(static_cast<uint32_t>(value < 0 ? value + (1 << size) - 1 : value), size);
  }
  void write_block(const std::array<float, 64>& in, const std::array<uint8_t, 64>& table, int& last_dc) {
    std::array<float, 64> rows{};
    for (std::size_t y = 0; y < 8; ++y)
      for (std::size_t u = 0; u < 8; ++u) {
        float sum = 0;
        for (std::size_t x = 0; x < 8; ++x) sum += in[y * 8 + x] * cosine_[u][x];
        rows[y * 8 + u] = sum;
      }
    std::array<int, 64> levels{};
    for (std::size_t i = 0; i < 64; ++i) {
      const std::size_t v = kZigzag[i] / 8, u = kZigzag[i] % 8;
      float sum = 0;
      for (std::size_t y = 0; y < 8; ++y) sum += rows[y * 8 + u] * cosine_[v][y];
      const float level = sum / static_cast<float>(table[kZigzag[i]]);
      levels[i] = static_cast<int>(level < 0 ? level - 0.5F : level + 0.5F);
    }
    const int change = levels[0] - last_dc;
    last_dc = levels[0];
    const auto size = size_of(change);
    put_bits(dc_[size].bits, dc_[size].length);
    put_value(change, size);
    unsigned zeros = 0;
    for (std::size_t i = 1; i < 64; ++i) {
      const int level = std::clamp(levels[i], -1023, 1023);
      if (!level) {
        ++zeros;
        continue;
      }
      for (; zeros > 15; zeros -= 16) put_bits(ac_[0xf0].bits, ac_[0xf0].length);
      const auto bits = size_of(level);
      const auto& code = ac_[zeros << 4 | bits];
      put_bits(code.bits, code.length);
      put_value(level, bits);
      zeros = 0;
    }
    if (zeros) put_bits(ac_[0].bits, ac_[0].length);
  }

  std::vector<uint8_t>& out_;
  std::array<uint8_t, 64> luma_{}, chroma_{};
  std::array<Code, 256> dc_{}, ac_{};
  std::array<std::array<float, 8>, 8> cosine_{};
  uint32_t pending_ = 0;
  unsigned bits_ = 0;
};
} // namespace jpeg

// Empty when the picture's size does not fit the format.
inline std::vector<uint8_t> encode_jpeg(std::span<const uint8_t> yuyv, unsigned width, unsigned height,
                                        unsigned quality) {
  std::vector<uint8_t> out;
  out.reserve(yuyv.size() / 8);
  if (quality < 1 || quality > 95 || !jpeg::Encoder(quality, out).encode(yuyv, width, height)) out.clear();
  return out;
}

} // namespace stackchan::standalone
