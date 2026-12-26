// SPDX-License-Identifier: MIT
// Packs a recorded question for upload: 24 kHz PCM16 to 16 kHz IMA ADPCM WAV.
// About 8 KB per second instead of 48 KB, which a weak Wi-Fi link can carry.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace stackchan::standalone {
namespace speechwav {
constexpr uint32_t kRate = 16000;
constexpr size_t kBlockBytes = 256;
constexpr size_t kBlockSamples = (kBlockBytes - 4) * 2 + 1;
constexpr size_t kHeaderBytes = 60;

constexpr size_t samples_16k(size_t samples_24k) { return samples_24k * 2 / 3; }
constexpr size_t encoded_size(size_t samples_24k) {
  return kHeaderBytes +
         (samples_16k(samples_24k) + kBlockSamples - 1) / kBlockSamples * kBlockBytes;
}

inline constexpr std::array<int16_t, 89> kSteps{
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,
    25,    28,    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,
    88,    97,    107,   118,   130,   143,   157,   173,   190,   209,   230,   253,   279,
    307,   337,   371,   408,   449,   494,   544,   598,   658,   724,   796,   876,   963,
    1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,  2272,  2499,  2749,  3024,  3327,
    3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,  9493,  10442, 11487,
    12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
inline constexpr std::array<int8_t, 8> kStepChange{-1, -1, -1, -1, 2, 4, 6, 8};

// Smoothed sample at 24 kHz, so the 3:2 step does not fold high sounds back.
inline int32_t smooth(std::span<const int16_t> pcm, size_t at) {
  const size_t last = pcm.size() - 1;
  const auto here = std::min(at, last);
  return (pcm[here == 0 ? 0 : here - 1] + 2 * pcm[here] + pcm[std::min(here + 1, last)]) / 4;
}
inline int32_t sample_16k(std::span<const int16_t> pcm, size_t n) {
  const size_t at = n * 3 / 2;
  return n % 2 == 0 ? smooth(pcm, at) : (smooth(pcm, at) + smooth(pcm, at + 1)) / 2;
}
} // namespace speechwav

// Lifts a distant voice to a usual level. Never lowers it.
inline int32_t upload_gain_q8(std::span<const int16_t> pcm) {
  int32_t peak = 1;
  for (const int32_t sample : pcm) peak = std::max(peak, sample < 0 ? -sample : sample);
  return std::clamp<int32_t>(20000 * 256 / peak, 256, 16 * 256);
}

// Returns an empty buffer for an empty recording. The caller wipes the result.
inline std::vector<uint8_t> speech_wav(std::span<const int16_t> pcm24k) {
  using namespace speechwav;
  const size_t count = samples_16k(pcm24k.size());
  if (count == 0) return {};
  std::vector<uint8_t> out;
  out.reserve(encoded_size(pcm24k.size()));
  const auto tag = [&](std::string_view name) { out.insert(out.end(), name.begin(), name.end()); };
  const auto put = [&](uint32_t value, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>(value >> (8 * i)));
  };
  const size_t blocks = (count + kBlockSamples - 1) / kBlockSamples;
  const auto data = static_cast<uint32_t>(blocks * kBlockBytes);
  tag("RIFF"); put(data + kHeaderBytes - 8, 4); tag("WAVEfmt "); put(20, 4);
  put(0x11, 2); put(1, 2); put(kRate, 4);
  put(static_cast<uint32_t>(kRate * kBlockBytes / kBlockSamples), 4);
  put(kBlockBytes, 2); put(4, 2); put(2, 2); put(kBlockSamples, 2);
  tag("fact"); put(4, 4); put(static_cast<uint32_t>(blocks * kBlockSamples), 4);
  tag("data"); put(data, 4);
  const int32_t gain = upload_gain_q8(pcm24k);
  int32_t index = 0;
  for (size_t block = 0; block < blocks; ++block) {
    const size_t first = block * kBlockSamples;
    const auto value = [&](size_t i) -> int32_t {
      if (i >= count) return 0;
      return std::clamp<int32_t>(sample_16k(pcm24k, i) * gain / 256, -32768, 32767);
    };
    int32_t predicted = value(first);
    put(static_cast<uint16_t>(predicted), 2);
    put(static_cast<uint32_t>(index), 2);
    uint8_t low = 0;
    for (size_t i = 1; i < kBlockSamples; ++i) {
      const int32_t step = kSteps[static_cast<size_t>(index)];
      int32_t difference = value(first + i) - predicted, change = step >> 3;
      uint8_t code = 0;
      if (difference < 0) { code = 8; difference = -difference; }
      if (difference >= step) { code |= 4; difference -= step; change += step; }
      if (difference >= step >> 1) { code |= 2; difference -= step >> 1; change += step >> 1; }
      if (difference >= step >> 2) { code |= 1; change += step >> 2; }
      predicted = std::clamp<int32_t>(code & 8 ? predicted - change : predicted + change,
                                      -32768, 32767);
      index = std::clamp<int32_t>(index + kStepChange[code & 7], 0, 88);
      if (i % 2 == 1) low = code;
      else out.push_back(static_cast<uint8_t>(low | code << 4));
    }
  }
  return out;
}

} // namespace stackchan::standalone
