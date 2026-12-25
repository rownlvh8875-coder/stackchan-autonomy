// SPDX-License-Identifier: MIT
// How the microphone did while the robot spoke its latest answer. Numbers only.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace stackchan::standalone {

class OverTrace final {
 public:
  // Answers so far, whether the microphone opened, blocks of 10 ms heard, the
  // block in which somebody talked over the robot or 0, how close it came and
  // how much was needed, the mean level of microphone and loudspeaker signal,
  // and the echo of the eight bands in dB plus 100.
  enum class Part : uint8_t { answer, open, blocks, fired, most, enough, mic, speaker, slowest_us, left };
  static constexpr std::size_t kParts = static_cast<std::size_t>(Part::left) + 8;
  static void set(Part part, uint32_t value, std::size_t offset = 0) {
    values_[static_cast<std::size_t>(part) + offset].store(value);
  }
  static uint32_t get(Part part) { return values_[static_cast<std::size_t>(part)].load(); }
  static std::array<uint32_t, kParts> read() {
    std::array<uint32_t, kParts> copy{};
    for (std::size_t i = 0; i < kParts; ++i) copy[i] = values_[i].load();
    return copy;
  }

 private:
  inline static std::array<std::atomic<uint32_t>, kParts> values_{};
};

} // namespace stackchan::standalone
