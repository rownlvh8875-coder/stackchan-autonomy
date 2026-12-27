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
  // Completed prefix writes on this boot, and duration of the latest one.
  inline static std::atomic<uint32_t> lead_count{}, lead_ms{};
  inline static std::atomic_bool lead_ready{};
  // Answers so far, whether the microphone opened, blocks of 10 ms heard, the
  // block in which somebody talked over the robot or 0, how close it came and
  // how much was needed, the mean level of microphone and loudspeaker signal,
  // the slowest block in microseconds, and what is left of the echo in the eight
  // bands against the loudspeaker's signal, in dB plus 100. The last two are the
  // levels left in the microphone and of the loudspeaker when it came closest.
  enum class Part : uint8_t { answer, open, blocks, fired, most, enough, mic, speaker, slowest_us, left, rest = left + 8, far };
  static constexpr std::size_t kParts = static_cast<std::size_t>(Part::far) + 1;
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

// Levels of the first 20 ms steps after the microphone opened for the latest
// question without a wake word. Shows how long the microphone cracks.
struct OpenTrace {
  inline static std::array<std::atomic<uint32_t>, 16> level{};
  // The latest answer: milliseconds of sound that had arrived by the time in
  // milliseconds after the start of playback at which it was complete.
  inline static std::atomic<uint32_t> arrived{}, arriving{};
  // Function calls that arrived, that a longer question made void, and pictures refused
  // for want of a word that asks for one or because the robot already spoke.
  inline static std::atomic<uint32_t> calls{}, dropped{}, unasked{}, busy{};
  // Since the start of playback: microseconds the network task waited for data, read
  // it, and worked on it, and how many bytes and messages came.
  enum Link : std::size_t { waited, read, worked, bytes, messages, kLink };
  inline static std::array<std::atomic<uint32_t>, kLink> link{};
};

} // namespace stackchan::standalone
