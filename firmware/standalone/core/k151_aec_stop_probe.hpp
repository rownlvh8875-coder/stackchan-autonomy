// SPDX-License-Identifier: MIT
#pragma once

#include "audio_wipe.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <optional>

namespace stackchan::standalone {

// Diagnostic analysis of a contiguous 24 kHz, four-slot PCM16 stream. The
// sample origin and STOP position must come from the same verified timebase.
// This class cannot establish clock alignment or a physical pin transition.
class K151AecStopProbe final {
 public:
  static constexpr uint32_t kSampleRate = 24'000;
  static constexpr uint32_t kSlots = 4;
  static constexpr uint32_t kReferenceSlot = 1;
  static constexpr uint32_t kFrameBits = kSlots * 16;
  static constexpr uint32_t kBclkHz = kSampleRate * kFrameBits;
  static constexpr uint32_t kFramesPerBlock = 240;
  static constexpr uint32_t kSpectrumFrames = kSampleRate / 500; // Two 1 ms windows.
  static constexpr uint32_t kMaxFrames = 3 * kSampleRate;
  static constexpr uint32_t kBaselineFrames = 3 * kFramesPerBlock;
  static constexpr uint32_t kAfterStopFrames = 5 * kFramesPerBlock;

  enum class Fault { none, sequence, clipping, tone_lost, tone_missing, near_natural_end };
  Fault fault() const { return fault_; }

  struct CoherenceFailures {
    uint32_t windows = 0;
    uint32_t centered_pass_windows = 0;
    uint32_t dominant_sample_windows = 0;
    uint64_t total_energy = 0;
    uint64_t dc_energy = 0;
    uint64_t residual_energy = 0;
  };

  struct PhaseContinuity {
    uint32_t blocks = 0;
    uint64_t vector_sum_sq = 0;
    uint64_t window_sum_sq = 0;
  };

  struct ReferenceLevels {
    uint64_t baseline_energy_max = 0;
    uint64_t playback_energy_max = 0;
    uint64_t tone_energy_max = 0;
    uint32_t playback_windows = 0;
    uint32_t energy_pass_windows = 0;
    uint32_t coherent_windows = 0;
    uint32_t longest_tone_run = 0;
    CoherenceFailures coherence_failures{};
    PhaseContinuity phase_continuity{};
  };
  const ReferenceLevels& reference_levels() const { return levels_; }

  struct PostStopLevels {
    struct Centered {
      uint32_t first_frame = 0;
      uint32_t quiet_windows = 0;
      uint32_t longest_quiet_run = 0;
      uint32_t trailing_quiet_run = 0;
      uint32_t last_tone_end_ms = 0;
    };

    uint32_t windows = 0;
    uint32_t quiet_windows = 0;
    uint32_t longest_quiet_run = 0;
    uint32_t last_tone_end_ms = 0;
    uint64_t quiet_limit = 0;
    uint64_t total_energy = 0;
    uint64_t dc_energy = 0;
    uint64_t tone_energy = 0;
    Centered centered{};
  };
  const PostStopLevels& post_stop_levels() const { return post_stop_; }

  struct Cutoff {
    uint32_t stop_frame;
    uint32_t first_possible_frame; // Start of the last tone-bearing window.
    uint32_t quiet_by_frame;       // End of the first window of sustained quiet.
  };

  // Takes ownership of only the transient block contents. Other slots are
  // never read by the analyzer, and the whole block is wiped on every exit.
  bool observe(uint32_t first, std::span<int16_t> block) {
    return observe(first, block, [](auto, uint16_t) {});
  }

  // Spectrum inspection runs before the wipe. Each set bit marks a failed
  // 1 ms window in a fully evaluated pair in this same block.
  template <class ObserveBands>
  bool observe(uint32_t first, std::span<int16_t> block, ObserveBands observe_bands) {
    ScopedPcmWipe wipe{block};
    if (phase_ == Phase::fault || block.size() != kFramesPerBlock * kSlots ||
        first != next_frame_ || first > kMaxFrames - kFramesPerBlock ||
        (phase_ == Phase::baseline && next_frame_ >= kBaselineFrames))
      return reject();
    static_assert(kSpectrumFrames == 2 * kWindowFrames);
    static_assert(kFramesPerBlock / kWindowFrames <= 16);
    BlockProjection projection{};
    uint16_t failed_windows = 0;
    uint32_t offset = 0;
    for (; offset < kFramesPerBlock; offset += kWindowFrames) {
      const auto view = block.subspan(offset * kSlots, kWindowFrames * kSlots);
      const auto failures_before = levels_.coherence_failures.windows;
      if (!observe_window(first + offset, view, projection)) break;
      if (levels_.coherence_failures.windows != failures_before)
        failed_windows |= static_cast<uint16_t>(1u << (offset / kWindowFrames));
    }
    const auto completed_windows = 2 * (offset / kSpectrumFrames);
    failed_windows &= static_cast<uint16_t>((1u << completed_windows) - 1);
    observe_bands(std::span<const int16_t, kFramesPerBlock * kSlots>(block), failed_windows);
    if (offset != kFramesPerBlock) return false;
    if (phase_ == Phase::tone) {
      auto& phase = levels_.phase_continuity;
      ++phase.blocks;
      phase.vector_sum_sq += static_cast<uint64_t>(
          projection.sine * projection.sine + projection.cosine * projection.cosine);
      phase.window_sum_sq += projection.window_sum_sq;
    }
    next_frame_ += kFramesPerBlock;
    return true;
  }

  bool begin_tone(uint32_t planned_tone_end) {
    if (phase_ != Phase::baseline || next_frame_ != kBaselineFrames ||
        planned_tone_end <= next_frame_ + kAfterStopFrames || planned_tone_end > kMaxFrames)
      return reject();
    // Use the highest observed quiet-window energy, with a 6 dB margin.
    // These are diagnostic criteria for the synthetic stimulus only.
    quiet_limit_ = 4 * std::max<uint64_t>(levels_.baseline_energy_max, 1);
    post_stop_.quiet_limit = quiet_limit_;
    planned_end_frame_ = planned_tone_end;
    phase_ = Phase::tone;
    return true;
  }

  // Supply the frame before analyzing its DMA block. A task/USB receipt time
  // is not a substitute for a sample index synchronized to this stream.
  bool mark_stop(uint32_t frame) {
    if (phase_ != Phase::tone || frame < next_frame_ || frame - next_frame_ >= kFramesPerBlock)
      return reject();
    if (tone_run_ < kStableToneWindows) return reject(Fault::tone_missing);
    if (frame > planned_end_frame_ - kAfterStopFrames) return reject(Fault::near_natural_end);
    stop_frame_ = frame;
    post_stop_.centered.first_frame = next_frame_ + kFramesPerBlock;
    phase_ = Phase::after_stop;
    return true;
  }

  std::optional<Cutoff> cutoff() const {
    if (phase_ != Phase::after_stop || next_frame_ < stop_frame_ + kAfterStopFrames ||
        quiet_run_ < kStableQuietWindows ||
        quiet_start_ + kStableQuietWindows * kWindowFrames > planned_end_frame_)
      return std::nullopt;
    return Cutoff{stop_frame_, last_tone_frame_, quiet_start_ + kWindowFrames};
  }

 private:
  enum class Phase { baseline, tone, after_stop, fault };
  static constexpr uint32_t kWindowFrames = 24; // One 1 kHz period and 1 ms at 24 kHz.
  static constexpr uint32_t kStableToneWindows = 10;
  static constexpr uint32_t kStableQuietWindows = 10;
  static constexpr std::array<int, kWindowFrames> kSine{
      0, 17, 32, 45, 55, 62, 64, 62, 55, 45, 32, 17,
      0, -17, -32, -45, -55, -62, -64, -62, -55, -45, -32, -17};

  struct BlockProjection {
    int64_t sine = 0;
    int64_t cosine = 0;
    uint64_t window_sum_sq = 0;

    void add(int64_t s, int64_t c) {
      // Keep the sum of squares over the entire run within uint64_t.
      // Scaling applies only to this aggregate, independent of the STOP test.
      s /= 16;
      c /= 16;
      sine += s;
      cosine += c;
      window_sum_sq += static_cast<uint64_t>(s * s + c * c);
    }
  };

  bool observe_window(uint32_t first, std::span<const int16_t> window, BlockProjection& block) {
    uint64_t energy = 0;
    int64_t sine = 0, cosine = 0, sum = 0;
    int64_t low = std::numeric_limits<int16_t>::max(), high = std::numeric_limits<int16_t>::min();
    for (uint32_t i = 0; i < kWindowFrames; ++i) {
      const int64_t sample = window[i * kSlots + kReferenceSlot];
      if (sample == std::numeric_limits<int16_t>::min() ||
          sample == std::numeric_limits<int16_t>::max())
        return reject(Fault::clipping);
      energy += static_cast<uint64_t>(sample * sample);
      sine += sample * kSine[i];
      cosine += sample * kSine[(i + kWindowFrames / 4) % kWindowFrames];
      sum += sample;
      low = std::min(low, sample);
      high = std::max(high, sample);
    }
    if (phase_ == Phase::baseline) {
      levels_.baseline_energy_max = std::max(levels_.baseline_energy_max, energy);
      return true;
    }
    // Require both energy above the quiet floor and coherent energy near the
    // stimulus frequency. The two correlations allow arbitrary signal phase.
    const auto projection = static_cast<uint64_t>(sine * sine + cosine * cosine);
    const auto tone_floor = 16 * quiet_limit_;
    const bool above_floor = energy >= tone_floor;
    const bool coherent = energy != 0 && projection >= energy * kWindowFrames * 1024;
    const bool tone = above_floor && coherent;
    if (phase_ == Phase::tone) {
      block.add(sine, cosine);
      ++levels_.playback_windows;
      levels_.playback_energy_max = std::max(levels_.playback_energy_max, energy);
      // The two quadratures use a basis scaled by 64. Normalize the
      // projection onto that basis to approximate energy at 1 kHz.
      const auto tone_energy = std::min(energy, projection / (kWindowFrames * 2048));
      levels_.tone_energy_max = std::max(levels_.tone_energy_max, tone_energy);
      levels_.energy_pass_windows += above_floor;
      levels_.coherent_windows += coherent;
      if (tone) levels_.longest_tone_run = std::max(levels_.longest_tone_run, tone_run_ + 1);
      if (above_floor && !coherent) {
        // Both bases sum to zero, so subtracting the mean leaves projection
        // intact. Use exact scaled energy for the diagnostic threshold check.
        const auto dc_scaled = static_cast<uint64_t>(sum * sum);
        const auto ac_scaled = kWindowFrames * energy - dc_scaled;
        const auto dc_energy = dc_scaled / kWindowFrames;
        const auto ac_energy = energy - dc_energy;
        auto& failures = levels_.coherence_failures;
        ++failures.windows;
        failures.centered_pass_windows += ac_scaled >= kWindowFrames * tone_floor &&
                                          projection >= ac_scaled * 1024;
        // The sample furthest from the mean is an endpoint. Scale both
        // energies by the square of the window length to keep this exact.
        const auto peak = std::max(high * kWindowFrames - sum, sum - low * kWindowFrames);
        const auto peak_energy_scaled = static_cast<uint64_t>(peak * peak);
        failures.dominant_sample_windows += ac_scaled != 0 &&
                                            2 * peak_energy_scaled >= kWindowFrames * ac_scaled;
        failures.total_energy += energy;
        failures.dc_energy += dc_energy;
        failures.residual_energy += ac_energy - std::min(ac_energy, tone_energy);
      }
    }
    if (tone) last_tone_frame_ = first;

    if (phase_ == Phase::tone || first + kWindowFrames <= stop_frame_) {
      if (!tone && tone_run_ >= kStableToneWindows) return reject(Fault::tone_lost);
      tone_run_ = tone ? tone_run_ + 1 : 0;
      return true;
    }
    if (energy <= quiet_limit_) {
      if (quiet_run_++ == 0) quiet_start_ = first;
    } else {
      quiet_run_ = 0;
    }
    if (first >= post_stop_.centered.first_frame)
      observe_post_stop(energy, static_cast<uint64_t>(sum * sum), projection, tone);
    return true;
  }

  void observe_post_stop(uint64_t energy, uint64_t dc_scaled, uint64_t projection, bool tone) {
    // Exclude the descriptor containing STOP. It can contain pre-STOP tone.
    const auto dc = dc_scaled / kWindowFrames;
    ++post_stop_.windows;
    post_stop_.total_energy += energy;
    post_stop_.dc_energy += dc;
    post_stop_.tone_energy += std::min(energy - dc, projection / (kWindowFrames * 2048));
    if (tone) post_stop_.last_tone_end_ms = post_stop_.windows;
    if (energy <= quiet_limit_) {
      ++post_stop_.quiet_windows;
      post_stop_.longest_quiet_run =
          std::max(post_stop_.longest_quiet_run, std::min(quiet_run_, post_stop_.windows));
    }

    // Track ordered evidence without rounding the mean or rewriting PCM.
    // These counters are diagnostic only and never feed the existing cutoff.
    auto& centered = post_stop_.centered;
    const auto ac_scaled = kWindowFrames * energy - dc_scaled;
    const auto limit_scaled = kWindowFrames * quiet_limit_;
    if (ac_scaled <= limit_scaled) {
      ++centered.quiet_windows;
      ++centered.trailing_quiet_run;
      centered.longest_quiet_run = std::max(centered.longest_quiet_run, centered.trailing_quiet_run);
    } else {
      centered.trailing_quiet_run = 0;
    }
    if (ac_scaled >= 16 * limit_scaled && projection >= ac_scaled * 1024)
      centered.last_tone_end_ms = post_stop_.windows;
  }

  bool reject(Fault fault = Fault::sequence) {
    if (fault_ == Fault::none) fault_ = fault;
    phase_ = Phase::fault;
    return false;
  }

  Phase phase_ = Phase::baseline;
  Fault fault_ = Fault::none;
  uint32_t next_frame_ = 0;
  uint32_t planned_end_frame_ = 0;
  uint32_t stop_frame_ = 0;
  uint32_t last_tone_frame_ = 0;
  uint32_t tone_run_ = 0;
  uint32_t quiet_run_ = 0;
  uint32_t quiet_start_ = 0;
  ReferenceLevels levels_;
  PostStopLevels post_stop_;
  uint64_t quiet_limit_ = 0;
};

}  // namespace stackchan::standalone
