// SPDX-License-Identifier: MIT
// Lets the name recognizer rest while the room is quiet. It compares only the
// loudness of short pieces of sound; nothing is recognized or kept here.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>

namespace stackchan::standalone {

class SpeechGate {
 public:
  enum class Step { listen, rest_begins, rest };
  // The recognizer names a phrase up to 1.1 s after its last sound.
  static constexpr unsigned kQuietChunks = 40; // 1.3 s of 32 ms chunks.

  Step next(std::span<const int16_t> pcm) {
    const float level = loudness(pcm);
    // The quietest recent level, rising by 6 % a second so that a fan or an air
    // conditioner becomes the new silence.
    // The microphone starts with silence of its own, which is not the room's.
    if (starting_) --starting_;
    else floor_ = floor_ < 0 || level < floor_ ? level : std::max(floor_ * 1.002F, floor_ + 0.05F);
    const bool loud = floor_ >= 0 && level > std::max(floor_ * 1.5F, floor_ + 3.0F);
    if (loud) {
      ++loud_chunks_;
      quiet_ = 0;
      resting_ = false;
      return Step::listen;
    }
    if (resting_) return Step::rest;
    if (++quiet_ < kQuietChunks) return Step::listen;
    resting_ = true;
    return Step::rest_begins;
  }
  // While idle keep a longer local prefix if air conditioning or room
  // noise could hide a soft onset. This buffer never goes to the cloud.
  size_t prefix_chunks() const { return floor_ >= 120.0F ? 7U : 4U; }

  // Listen at once, for example after an answer. The room stays known.
  void wake() {
    starting_ = kStartChunks;
    quiet_ = 0;
    resting_ = false;
  }

  // How often it was loud since power-on. Loudness only.
  uint32_t loud_chunks() const { return loud_chunks_; }

 private:
  static constexpr unsigned kStartChunks = 10; // 0.3 s.
  // Steps between neighbouring samples: hum and rumble hardly count, and a
  // constant offset not at all.
  static float loudness(std::span<const int16_t> pcm) {
    if (pcm.size() < 2) return 0;
    int64_t sum = 0;
    for (std::size_t i = 1; i < pcm.size(); ++i) sum += std::abs(int32_t{pcm[i]} - pcm[i - 1]);
    return static_cast<float>(sum) / static_cast<float>(pcm.size() - 1);
  }
  float floor_ = -1;
  unsigned quiet_ = 0, starting_ = kStartChunks;
  uint32_t loud_chunks_ = 0;
  bool resting_ = false;
};

} // namespace stackchan::standalone
