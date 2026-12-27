// SPDX-License-Identifier: MIT
// Owner task only. An optional, one-use prefix for a direct spoken follow-up.
#pragma once

#include "question_capture.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>

namespace stackchan::standalone {

class InterruptionLead final {
 public:
  using Clock = uint64_t (*)();
  static constexpr size_t kHop = 120; // 10 ms, echo-reduced mono at 12 kHz.
  static constexpr size_t kMaxMs = 1200;
  // Allow for the overlap-add window and filter delay inside the 1.2 s limit.
  static constexpr size_t kBlocks = kMaxMs / 10 - 2;
  static constexpr size_t kSamples = kHop * kBlocks;
  // Match the detector's 320 ms evidence window plus a short unvoiced
  // consonant. A masked vowel can be its first confident decision.
  static constexpr size_t kOnsetBlocks = 37, kGapBlocks = 24;

  InterruptionLead() = default;
  InterruptionLead(const InterruptionLead&) = delete;
  InterruptionLead& operator=(const InterruptionLead&) = delete;
  ~InterruptionLead() { discard(); }

  bool prepare(QuestionCapture::Allocator allocate, Clock clock) {
    discard();
    if (!allocate || !clock) return false;
    pcm_ = allocate(kSamples);
    clock_ = clock;
    return bool(pcm_);
  }
  void begin() {
    discard();
    active_ = bool(pcm_);
  }
  bool active() const { return active_; }

  void discard() {
    if (used_) wipe_pcm({pcm_.get(), kSamples});
    if (active_) clear_overlap();
    active_ = false;
    used_ = next_ = recent_ = gap_ = 0;
    last_ = epoch_ = 0;
  }
  void discontinuity() {
    if (active_) begin();
  }

  // Called with the filtered output of one inverse FFT. Never retain raw
  // microphone samples. Keep only a short lead-in to the last speech cluster.
  template<class Sample>
  void append(bool voice, Sample sample) {
    if (!active_) return;
    const auto now = clock_();
    if (used_ && (now < last_ || now - last_ > 80)) begin();
    trim(now);
    last_ = now;
    ends_[next_] = static_cast<uint32_t>(now);
    auto* block = pcm_.get() + next_ * kHop;
    for (size_t i = 0; i < kHop; ++i) {
      const float v = sample(i, overlap_[i]);
      // The duplex microphone gain is 12 dB below the ordinary one.
      block[i] = std::isfinite(v) ? static_cast<int16_t>(std::clamp(4.F * v, -32767.F, 32767.F)) : 0;
    }
    next_ = (next_ + 1) % kBlocks;
    used_ = std::min(kBlocks, used_ + 1);
    if (voice) {
      if (!recent_) recent_ = std::min(used_, kOnsetBlocks);
      else recent_ = std::min(used_, recent_ + 1);
      gap_ = 0;
    } else if (recent_) {
      recent_ = ++gap_ > kGapBlocks ? 0 : std::min(used_, recent_ + 1);
    }
  }

  // Only called AFTER guarded playback reports confirmed standby and
  // a real interruption. No later wake or unrelated question may use it.
  void seal(uint64_t epoch) {
    if (!active_ || !recent_ || !epoch) return discard();
    active_ = false;
    epoch_ = epoch;
    clear_overlap();
    expire();
  }
  void expire() {
    if (epoch_) {
      trim(clock_());
      if (!available()) discard();
    }
  }
  template<class Begin, class Send>
  size_t consume(uint64_t epoch, Begin begin, Send send) {
    expire();
    const auto blocks = epoch && epoch == epoch_ ? available() : 0;
    if (!blocks) {
      discard();
      return 0;
    }
    epoch_ = 0;
    begin(blocks * 10);
    std::array<int16_t, kHop * 2> out{};
    ScopedPcmWipe wipe{out};
    int previous = 0;
    bool ok = true;
    for (size_t b = 0; b < blocks && ok; ++b) {
      auto* block = pcm_.get() + ((next_ + kBlocks - blocks + b) % kBlocks) * kHop;
      for (size_t i = 0; i < kHop; ++i) {
        out[2*i] = static_cast<int16_t>((previous + block[i]) / 2);
        out[2*i+1] = block[i];
        previous = block[i];
      }
      wipe_pcm({block, kHop});
      ok = send(std::span<const int16_t>(out));
    }
    discard();
    return ok ? blocks * 10 : 0;
  }

 private:
  void trim(uint64_t now) {
    // Remove the oldest blocks even during the handoff, including jitter
    // in the 10 ms input clock. These timestamps are never exported.
    while (used_) {
      const auto first = (next_ + kBlocks - used_) % kBlocks;
      if (static_cast<uint32_t>(now) - ends_[first] < kBlocks * 10) break;
      wipe_pcm({pcm_.get() + first * kHop, kHop});
      --used_;
    }
    recent_ = std::min(recent_, used_);
  }
  size_t available() const {
    const auto now = clock_();
    if (now < last_ || now - last_ >= kBlocks * 10) return 0;
    // Time spent draining the speaker and qualifying fresh speech also
    // consumes the window. Never attach a stale fragment after a pause.
    return std::min(recent_, kBlocks - size_t((now - last_ + 9) / 10));
  }
  void clear_overlap() {
    wipe_audio_bytes({reinterpret_cast<uint8_t*>(overlap_.data()), sizeof(overlap_)});
  }
  Clock clock_ = nullptr;
  QuestionCapture::Buffer pcm_{nullptr, nullptr};
  std::array<float, kHop> overlap_{};
  std::array<uint32_t, kBlocks> ends_{};
  size_t used_ = 0, next_ = 0, recent_ = 0, gap_ = 0;
  uint64_t last_ = 0, epoch_ = 0;
  bool active_ = false;
};

} // namespace stackchan::standalone
