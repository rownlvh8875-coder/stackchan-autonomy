// SPDX-License-Identifier: MIT
// Local timer sound. Three soft two-tone beeps, 24 kHz mono PCM16.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace stackchan::standalone {

inline constexpr int kAlarmPeak = 4096; // Same peak as the reviewed probe tone.

inline std::vector<int16_t> alarm_chime() {
  // One period of a sine in 24 steps, so a stride of 1 is 1 kHz at 24 kHz.
  constexpr std::array<int16_t, 24> wave{
      0, 1060, 2048, 2896, 3547, 3956, 4096, 3956, 3547, 2896, 2048, 1060,
      0, -1060, -2048, -2896, -3547, -3956, -4096, -3956, -3547, -2896, -2048, -1060};
  constexpr std::size_t tone = 4800, gap = 9600, ramp = 480;
  std::vector<int16_t> pcm(3 * (2 * tone + gap));
  for (std::size_t beep = 0; beep < 3; ++beep) {
    for (std::size_t note = 0; note < 2; ++note) {
      const std::size_t start = beep * (2 * tone + gap) + note * tone;
      for (std::size_t i = 0; i < tone; ++i) {
        const auto level = std::min({i, tone - i - 1, ramp});
        // 1 kHz, then 0.5 kHz by holding each step for two samples.
        const auto step = note == 0 ? i : i / 2;
        pcm[start + i] = static_cast<int16_t>(
            wave[step % wave.size()] * static_cast<int>(level) / static_cast<int>(ramp));
      }
    }
  }
  return pcm;
}

} // namespace stackchan::standalone
