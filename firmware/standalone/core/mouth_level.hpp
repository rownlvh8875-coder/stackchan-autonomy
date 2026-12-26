// SPDX-License-Identifier: MIT
// Loudness of the sound being played, shared with the face on the screen.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <span>

namespace stackchan::standalone {

class MouthLevel {
 public:
  // One 10 ms block. Opens at once and closes over a few blocks.
  static void hear(std::span<const int16_t> pcm) {
    int peak = 0;
    for (const auto sample : pcm) peak = std::max(peak, sample < 0 ? -static_cast<int>(sample) : sample);
    const int now = std::min(100, peak * 100 / kWideOpen);
    level_.store(static_cast<uint8_t>(std::max(now, level_.load() * 7 / 8)));
  }
  static void rest() { level_.store(0); }
  static uint8_t read() { return level_.load(); }

 private:
  static constexpr int kWideOpen = 14'000;
  static inline std::atomic<uint8_t> level_{0};
};

} // namespace stackchan::standalone
