// SPDX-License-Identifier: MIT
// When the robot may start a conversation itself. It only looks at how loud the
// room is: people have just been talking nearby and have stopped. No sound is
// recognized, kept or sent for this decision.
#pragma once

#include "gpt_agent.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <optional>

namespace stackchan::standalone {

class TalkFirst final {
 public:
  // Korean local time. Never in the evening when a child may sleep, or at night.
  static constexpr unsigned kFromMinute = 9 * 60, kUntilMinute = 20 * 60 + 30;
  static constexpr unsigned kTimesPerDay = 2;
  static constexpr uint64_t kMinute = 60'000;
  static constexpr uint64_t kAfterStart = 10 * kMinute;       // The robot has just been switched on.
  static constexpr uint64_t kAfterTalk = 3 * 60 * kMinute;    // Since any conversation or attempt.
  static constexpr uint64_t kEnoughVoiceMs = 8'000;           // Someone is here, not just a door.
  static constexpr uint64_t kForgetVoice = 3 * kMinute;
  static constexpr uint64_t kPauseMs = 4'000, kStillHereMs = 60'000; // Do not talk over people.
  static constexpr uint64_t kBurst = 1'000, kVoiceInBurst = 300;
  // For the report: whether it is allowed, loud time lately and quiet time, in ms.
  static inline std::atomic<uint32_t> seen_wanted{0}, seen_loud{0}, seen_quiet{0};

  // Loud time since power-on, as counted by the name recognizer.
  void hear(uint64_t loud_ms, uint64_t now_ms) {
    if (!started_ms_) started_ms_ = now_ms;
    if (loud_ms <= loud_ms_) {
      if (now_ms - last_loud_ms_ >= kForgetVoice) recent_ms_ = 0;
      return;
    }
    if (now_ms - burst_from_ >= kBurst) {
      burst_from_ = now_ms;
      burst_ms_ = 0;
    }
    burst_ms_ += loud_ms - loud_ms_;
    recent_ms_ += loud_ms - loud_ms_;
    loud_ms_ = loud_ms;
    // A click or a footstep does not mean that people still talk.
    if (burst_ms_ >= kVoiceInBurst) last_loud_ms_ = now_ms;
  }

  bool due(bool wanted, uint64_t last_talk_ms, uint64_t now_ms, uint64_t unix_seconds) const {
    seen_wanted = wanted;
    seen_loud = static_cast<uint32_t>(recent_ms_);
    seen_quiet = static_cast<uint32_t>(std::min<uint64_t>(now_ms - last_loud_ms_, UINT32_MAX));
    if (!wanted || !started_ms_ || now_ms - *started_ms_ < kAfterStart) return false;
    const auto local = agent::korea_seconds(unix_seconds);
    const auto minute = static_cast<unsigned>(local / 60 % (24 * 60));
    if (minute < kFromMinute || minute >= kUntilMinute) return false;
    if (agent::korea_day(unix_seconds) == day_ && times_ >= kTimesPerDay) return false;
    const auto last = std::max(last_talk_ms, last_try_ms_);
    if (last && now_ms - last < kAfterTalk) return false;
    const auto quiet = now_ms - last_loud_ms_;
    return recent_ms_ >= kEnoughVoiceMs && quiet >= kPauseMs && quiet < kStillHereMs;
  }
  // Call before speaking: a failed attempt also counts.
  void tried(uint64_t now_ms, uint64_t unix_seconds) {
    const auto today = agent::korea_day(unix_seconds);
    times_ = today == day_ ? times_ + 1 : 1;
    day_ = today;
    last_try_ms_ = now_ms;
    recent_ms_ = 0;
  }

 private:
  std::optional<uint64_t> started_ms_;
  uint64_t burst_from_ = 0, burst_ms_ = 0;
  uint64_t loud_ms_ = 0, recent_ms_ = 0, last_loud_ms_ = 0, last_try_ms_ = 0;
  uint16_t day_ = 0;
  unsigned times_ = 0;
};

} // namespace stackchan::standalone
