// SPDX-License-Identifier: MIT
#pragma once

#include "k151_aec_dma.hpp"
#include "k151_aec_spectrum.hpp"
#include "k151_aec_timeline.hpp"

namespace stackchan::standalone {

struct K151AecStopResult {
  K151AecTimeline::Bracket bracket;
  K151AecStopProbe::Cutoff cutoff;
  int64_t sampled_us;
};

class K151AecObservation final {
 public:
  const char* pump_baseline() { return pump(Probe::kBaselineFrames, -1, nullptr); }
  const char* pump_playback(int64_t (*read_stop)()) {
    return pump(Probe::kMaxFrames, -1, read_stop);
  }
  const char* pump_after_stop(int64_t sampled_us) {
    return pump(Probe::kMaxFrames, sampled_us, nullptr);
  }

  uint32_t frames() const { return timeline_.next_frame(); }
  const auto& reference_levels() const { return analyzer_.reference_levels(); }
  const auto& post_stop_levels() const { return analyzer_.post_stop_levels(); }
  const auto& spectrum() const { return spectrum_.summary(); }
  const char* begin_tone(uint32_t planned_end) {
    return analyzer_.begin_tone(planned_end) ? nullptr : analysis_failure();
  }

  const char* incomplete_reason() const {
    if (!bracket_) return "stop_bracket_missing";
    return window_complete() ? "reference_quiet_unverified" : "post_stop_window_incomplete";
  }

  std::optional<K151AecStopResult> result(int64_t sampled_us) const {
    if (!window_complete()) return std::nullopt;
    auto cutoff = analyzer_.cutoff();
    if (!cutoff || cutoff->quiet_by_frame <= cutoff->first_possible_frame) return std::nullopt;
    return K151AecStopResult{*bracket_, *cutoff, sampled_us};
  }

 private:
  using Probe = K151AecStopProbe;

  bool window_complete() const {
    return bracket_ && frames() >= bracket_->end_frame + Probe::kAfterStopFrames;
  }

  const char* analysis_failure() const {
    switch (analyzer_.fault()) {
      case Probe::Fault::clipping: return "reference_clipped";
      case Probe::Fault::tone_lost: return "reference_tone_lost";
      case Probe::Fault::tone_missing: return "reference_tone_missing";
      case Probe::Fault::near_natural_end: return "stop_near_natural_end";
      default: return "reference_sequence";
    }
  }

  const char* pump(uint32_t until_frame, int64_t sampled_us, int64_t (*read_stop)()) {
    ScopedPcmWipe wipe{block_};
    for (unsigned i = 0; i < 16 && frames() < until_frame; ++i) {
      if (read_stop && read_stop() >= 0) break;
      uint32_t first{};
      int64_t eof{};
      // Leave the newest DMA block available until the next EOF or STOP.
      // A STOP timestamp can be published just after this task checks it.
      if (!take_k151_aec_block(block_, first, eof, read_stop != nullptr)) break;
      if (!timeline_.accept(first, eof)) return "rx_timeline";
      if (sampled_us >= 0 && !bracket_) {
        bracket_ = timeline_.stop_bracket(sampled_us);
        if (!bracket_ && eof > sampled_us) return "stop_bracket_missing";
        if (bracket_ && !analyzer_.mark_stop(bracket_->first_frame)) return analysis_failure();
      }
      const bool accepted = read_stop && read_stop() < 0
          ? analyzer_.observe(first, block_, [this](auto pcm, uint16_t failed_windows) {
              spectrum_.observe(pcm, failed_windows);
            })
          : analyzer_.observe(first, block_);
      if (!accepted) return analysis_failure();
    }
    return k151_aec_dma_faulted() ? "rx_dma" : nullptr;
  }

  K151AecTimeline timeline_;
  Probe analyzer_;
  K151AecSpectrum spectrum_;
  std::optional<K151AecTimeline::Bracket> bracket_;
  std::array<int16_t, Probe::kFramesPerBlock * Probe::kSlots> block_{};
};

}  // namespace stackchan::standalone
