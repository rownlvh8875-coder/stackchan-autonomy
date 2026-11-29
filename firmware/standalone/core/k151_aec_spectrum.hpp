// SPDX-License-Identifier: MIT
#pragma once

#include "k151_aec_stop_probe.hpp"

namespace stackchan::standalone {

// Playback evidence only. Neither the spectrum nor missing windows influence
// the independent 1 kHz cutoff analyzer.
class K151AecSpectrum final {
 public:
  // 500 Hz spacing. The existing summary covers bins 1, 2 and 4.
  static constexpr std::array<unsigned, 21> kResidualBins{
      3, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24};

  struct FailureSummary {
    uint32_t windows = 0;
    uint32_t failed_windows = 0;
    uint64_t ac_energy = 0;
    std::array<uint64_t, 3> band_energy{}; // 500, 1000 and 2000 Hz.
    std::array<uint64_t, kResidualBins.size()> residual_energy{};
  };

  struct Summary {
    uint32_t windows = 0;
    uint64_t max_energy = 0;
    std::array<uint64_t, 3> peak_energy{}; // 500, 1000 and 2000 Hz.
    FailureSummary failure_spectrum{};
  };

  const Summary& summary() const { return summary_; }
  const FailureSummary& failure_summary() const { return summary_.failure_spectrum; }

  void observe(std::span<const int16_t, K151AecStopProbe::kFramesPerBlock *
                                      K151AecStopProbe::kSlots> block,
               uint16_t failed_windows = 0) {
    using Probe = K151AecStopProbe;
    static_assert(Probe::kFramesPerBlock % kFrames == 0);
    for (unsigned offset = 0; offset < Probe::kFramesPerBlock; offset += kFrames) {
      const auto failed_count = (failed_windows & 1u) + ((failed_windows >> 1) & 1u);
      observe_window(block.data() + offset * Probe::kSlots + Probe::kReferenceSlot, failed_count);
      failed_windows >>= 2;
    }
  }

 private:
  static constexpr unsigned kFrames = K151AecStopProbe::kSpectrumFrames;
  static constexpr std::array<int, kFrames> kSine{
      0, 8, 17, 24, 32, 39, 45, 51, 55, 59, 62, 63,
      64, 63, 62, 59, 55, 51, 45, 39, 32, 24, 17, 8,
      0, -8, -17, -24, -32, -39, -45, -51, -55, -59, -62, -63,
      -64, -63, -62, -59, -55, -51, -45, -39, -32, -24, -17, -8};

  static uint64_t residual_estimate(const int16_t* slot, unsigned bin) {
    constexpr auto stride = K151AecStopProbe::kSlots;
    int32_t sine = 0, cosine = 0;
    if (bin == kFrames / 2) {
      for (unsigned i = 0; i < kFrames; i += 2)
        cosine += int32_t{slot[i * stride]} - slot[(i + 1) * stride];
      // The 12 kHz Nyquist bin has only one real component.
      return static_cast<uint64_t>(int64_t{cosine} * cosine) / kFrames;
    }
    // The second half has the same basis for even bins and its negative
    // for odd bins. Folding it avoids a second set of dot products.
    const int sign = bin % 2 ? -1 : 1;
    unsigned phase = 0;
    for (unsigned i = 0; i < kFrames / 2; ++i) {
      const int32_t sample = slot[i * stride] + sign * slot[(i + kFrames / 2) * stride];
      sine += sample * kSine[phase];
      cosine += sample * kSine[(phase + kFrames / 4) % kFrames];
      phase += bin;
      if (phase >= kFrames) phase -= kFrames;
    }
    const auto projection = static_cast<uint64_t>(int64_t{sine} * sine + int64_t{cosine} * cosine);
    return projection / (kFrames * 2048);
  }

  void observe_window(const int16_t* slot, unsigned failed_windows) {
    std::array<int64_t, 3> sine{}, cosine{};
    int64_t sum = 0;
    uint64_t energy = 0;
    for (unsigned i = 0; i < kFrames; ++i) {
      const int64_t sample = slot[i * K151AecStopProbe::kSlots];
      if (sample == std::numeric_limits<int16_t>::min() ||
          sample == std::numeric_limits<int16_t>::max())
        return;
      energy += static_cast<uint64_t>(sample * sample);
      sum += sample;
      for (unsigned band = 0; band < sine.size(); ++band) {
        const auto phase = i << band;
        sine[band] += sample * kSine[phase % kFrames];
        cosine[band] += sample * kSine[(phase + kFrames / 4) % kFrames];
      }
    }
    ++summary_.windows;
    summary_.max_energy = std::max(summary_.max_energy, energy);
    auto& failure = summary_.failure_spectrum;
    uint64_t remaining_ac = 0;
    if (failed_windows) {
      ++failure.windows;
      failure.failed_windows += failed_windows;
      remaining_ac = energy - static_cast<uint64_t>(sum * sum) / kFrames;
      failure.ac_energy += remaining_ac;
    }
    for (unsigned band = 0; band < sine.size(); ++band) {
      const auto projection = static_cast<uint64_t>(
          sine[band] * sine[band] + cosine[band] * cosine[band]);
      auto& peak = summary_.peak_energy[band];
      const auto estimate = std::min(energy, projection / (kFrames * 2048));
      peak = std::max(peak, estimate);
      if (failed_windows) {
        const auto attributed = std::min(remaining_ac, estimate);
        failure.band_energy[band] += attributed;
        remaining_ac -= attributed;
      }
    }
    if (failed_windows) {
      for (unsigned i = 0; i < kResidualBins.size() && remaining_ac; ++i) {
        const auto attributed = std::min(remaining_ac, residual_estimate(slot, kResidualBins[i]));
        failure.residual_energy[i] += attributed;
        remaining_ac -= attributed;
      }
    }
  }

  Summary summary_;
};

}  // namespace stackchan::standalone
