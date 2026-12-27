// SPDX-License-Identifier: MIT
// An authenticated test utterance is mixed ONLY at the local echo detector.
// No buffer in this class can hold microphone audio or a speaker reference.
#pragma once
#include "talk_over.hpp"
#include <algorithm>
#include <cstdint>
#include <span>

namespace stackchan::standalone::lan::voice {
inline bool sound_window(int64_t utc) {
  if (utc <= 0) return false;
  const auto second = (utc % 86400 + 9 * 3600) % 86400;
  return second >= 9 * 3600 && second + 30 < 21 * 3600;
}

struct OverInput {
  static constexpr size_t block = TalkOver::kBlock;
  std::span<const int16_t> synthetic;
  unsigned delay;
  uint64_t started = 0;
  size_t consumed = 0;
  unsigned blocks = 0, overlap = 0;
  bool started_playing = false;
  // Keep only a view of the original authenticated laptop PCM. The
  // working view moves past leading silence for detection latency.
  std::span<const int16_t> original = synthetic;

  static bool audible(std::span<const int16_t> samples, int gain_divisor) {
    return std::any_of(samples.begin(),samples.end(),[gain_divisor](int16_t s) {
      return s/gain_divisor > 96 || s/gain_divisor < -96;
    });
  }
  // Align the *voiced* onset to playback. A TTS pre-roll of 120 ms
  // could put the entire first syllable inside the speaker's next pause.
  // Run once outside the real-time path. This affects only the detector
  // and the legacy tail-only mode.
  void align_onset() {
    if (started || consumed) return;
    while (synthetic.size() >= block && !audible(synthetic.first(block),4))
      synthetic = synthetic.subspan(block);
  }

  // Never start in silence. Count only voiced blocks against actual playback.
  bool mix(std::span<int16_t,block> local, std::span<const int16_t,block> reference, uint64_t now) {
    const bool sounding = audible(reference,1);
    started_playing |= sounding;
    if (!started_playing || ++blocks <= delay || (!started && !sounding) ||
        synthetic.size()-consumed < block) return false;
    if (!started) started = now;
    auto part = synthetic.subspan(consumed,block);
    if (sounding && audible(part,4)) ++overlap;
    for (size_t i=0;i<block;++i)
      local[i] = static_cast<int16_t>(std::clamp(int(local[i])+int(part[i])/4,-32768,32767));
    consumed += block;
    return true;
  }
  // Both the detector clock and actual hardware drain/standby must be past
  // the cut. Round up to a whole 10ms block. Never rewind or replay a prefix.
  std::span<const int16_t> remaining(uint64_t quiet) const {
    if (!started || quiet < started || quiet-started >= 8000 || !overlap) return {};
    const auto cut = std::max(consumed, size_t((quiet-started+9)/10)*block);
    if (cut >= synthetic.size()) return {};
    const auto tail = synthetic.subspan(cut);
    if (tail.size()<2400 || tail.size()%block ||
        std::none_of(tail.begin(),tail.end(),[](int16_t v){ return v>64 || v< -64; })) return {};
    return tail;
  }

  // Called only after guarded playback (including verified standby)
  // succeeds. Neither the microphone nor the mixed blocks are candidates.
  std::span<const int16_t> follow_up(bool whole, bool stopped, uint64_t quiet) const {
    if (!stopped || !started || quiet < started || overlap < 2 || !consumed ||
        quiet - started >= 8000 || quiet - started > synthetic.size()/24 + 250) return {};
    return whole ? original : remaining(quiet);
  }
};
} // namespace stackchan::standalone::lan::voice
