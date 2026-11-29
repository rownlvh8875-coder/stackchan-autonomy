// SPDX-License-Identifier: MIT
#pragma once

#include "k151_aec_stop_probe.hpp"

namespace stackchan::standalone {

// Playback evidence only. Neither the spectrum nor missing windows influence
// the independent 1 kHz cutoff analyzer.
class K151AecSpectrum final {
 public:
  struct Summary {
    uint32_t windows = 0;
    uint64_t max_energy = 0;
    std::array<uint64_t, 3> peak_energy{}; // 500, 1000 and 2000 Hz.
  };

  const Summary& summary() const { return summary_; }

  void observe(std::span<const int16_t, K151AecStopProbe::kFramesPerBlock *
                                      K151AecStopProbe::kSlots> block) {
    using Probe = K151AecStopProbe;
    static_assert(Probe::kFramesPerBlock % kFrames == 0);
    for (unsigned offset = 0; offset < Probe::kFramesPerBlock; offset += kFrames)
      observe_window(block.data() + offset * Probe::kSlots + Probe::kReferenceSlot);
  }

 private:
  static constexpr unsigned kFrames = K151AecStopProbe::kSampleRate / 500;
  static constexpr std::array<int, kFrames> kSine{
      0, 8, 17, 24, 32, 39, 45, 51, 55, 59, 62, 63,
      64, 63, 62, 59, 55, 51, 45, 39, 32, 24, 17, 8,
      0, -8, -17, -24, -32, -39, -45, -51, -55, -59, -62, -63,
      -64, -63, -62, -59, -55, -51, -45, -39, -32, -24, -17, -8};

  void observe_window(const int16_t* slot) {
    std::array<int64_t, 3> sine{}, cosine{};
    uint64_t energy = 0;
    for (unsigned i = 0; i < kFrames; ++i) {
      const int64_t sample = slot[i * K151AecStopProbe::kSlots];
      if (sample == std::numeric_limits<int16_t>::min() ||
          sample == std::numeric_limits<int16_t>::max())
        return;
      energy += static_cast<uint64_t>(sample * sample);
      for (unsigned band = 0; band < sine.size(); ++band) {
        const auto phase = i << band;
        sine[band] += sample * kSine[phase % kFrames];
        cosine[band] += sample * kSine[(phase + kFrames / 4) % kFrames];
      }
    }
    ++summary_.windows;
    summary_.max_energy = std::max(summary_.max_energy, energy);
    for (unsigned band = 0; band < sine.size(); ++band) {
      const auto projection = static_cast<uint64_t>(
          sine[band] * sine[band] + cosine[band] * cosine[band]);
      auto& peak = summary_.peak_energy[band];
      peak = std::max(peak, std::min(energy, projection / (kFrames * 2048)));
    }
  }

  Summary summary_;
};

}  // namespace stackchan::standalone
