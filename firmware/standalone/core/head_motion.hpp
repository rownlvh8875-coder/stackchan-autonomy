// SPDX-License-Identifier: MIT
// Where the head should look in each state, and how it gets there. Pure
// arithmetic, so the whole movement can be checked without a robot.
#pragma once

#include "face_scene.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>

namespace stackchan::standalone::head {

// Tenths of a degree. Yaw is positive to one side, pitch is up. The factory
// firmware allows -1280..1280 and 30..870; the robot stays well inside.
struct Pose {
  int yaw = 0, pitch = 0;
  bool operator==(const Pose&) const = default;
};
inline constexpr int kMaxYaw = 220, kMinPitch = 40, kMaxPitch = 260;
inline constexpr Pose kHome{0, 110};

inline constexpr Pose limited(Pose p) {
  return {std::clamp(p.yaw, -kMaxYaw, kMaxYaw), std::clamp(p.pitch, kMinPitch, kMaxPitch)};
}

// The servos turn 0.3125 degrees per count and take 0 to 1000.
inline constexpr int kCounts = 1000;
inline constexpr int counts(int zero, int angle) { return std::clamp(zero + angle * 16 / 50, 0, kCounts); }
inline constexpr int angle(int zero, int count) { return (count - zero) * 50 / 16; }

// `since` is the time in the current mood. The head keeps still while the
// microphone records, because the motors can be heard.
inline Pose wanted(face::Mood mood, RobotFace feeling, uint32_t t, uint32_t since) {
  using face::Mood;
  switch (mood) {
    case Mood::asleep: return {0, 50};
    case Mood::listening: return {0, 170}; // Looks up at the speaker once.
    case Mood::thinking: {
      // Tilts away, then slowly to the other side while it takes longer.
      const int side = since / 3200 % 2 ? -1 : 1;
      return {side * 110, 210};
    }
    case Mood::speaking: {
      constexpr std::array<Pose, 6> beats{{{0, 35}, {30, 0}, {45, 25}, {0, -5}, {-35, 30}, {-20, 0}}};
      const auto beat = beats[since / 1500 % beats.size()]; // Mostly still, to hear an interruption.
      Pose p{beat.yaw, kHome.pitch + 30 + beat.pitch};
      if (feeling == RobotFace::happy) p.pitch += beat.pitch; // Livelier nods.
      if (feeling == RobotFace::sad) p.pitch -= 60;
      if (feeling == RobotFace::surprised && since < 900) p.pitch = 230;
      return p;
    }
    case Mood::oops: { // Shakes the head once, then looks down.
      if (since < 1400) return {since / 350 % 2 ? 90 : -90, 90};
      return {0, 60};
    }
    case Mood::alarm: return {since / 400 % 2 ? 80 : -80, 180};
    case Mood::calm: {
      // One short look around now and then. Mostly still, so that the wake
      // word is heard and the motors rest.
      constexpr uint32_t cycle = 47'000;
      const uint32_t at = t % cycle;
      if (since > 8000 && at >= 20'000 && at < 21'600) return {-130, 140};
      if (since > 8000 && at >= 21'600 && at < 23'200) return {90, 120};
      return kHome;
    }
  }
  return kHome;
}

// Follows the wanted pose with bounded speed and acceleration.
class Follower {
 public:
  static constexpr int kStepMs = 20;
  void start(Pose from) {
    yaw_ = {from.yaw * kScale, 0};
    pitch_ = {from.pitch * kScale, 0};
  }
  // One 20 ms step. Returns the pose for the servos.
  Pose step(Pose to, int speed, int acceleration) {
    return {move(yaw_, to.yaw, speed, acceleration), move(pitch_, to.pitch, speed, acceleration)};
  }
  bool resting() const { return yaw_.speed == 0 && pitch_.speed == 0; }

 private:
  static constexpr int kScale = 1000; // 1/1000 of a tenth of a degree.
  struct Axis { int64_t at = 0; int64_t speed = 0; }; // Speed per step.

  static int move(Axis& axis, int target, int speed, int acceleration) {
    // Units per second to scaled units per step.
    const int64_t top = int64_t{speed} * kScale * kStepMs / 1000;
    const int64_t gain = std::max<int64_t>(1, int64_t{acceleration} * kScale * kStepMs / 1000 * kStepMs / 1000);
    const int64_t left = int64_t{target} * kScale - axis.at;
    // The highest speed from which it can still stop at the target.
    int64_t allowed = 0;
    for (int64_t room = std::abs(left); allowed < top && room >= allowed + gain; allowed += gain) room -= allowed + gain;
    const int64_t want = left < 0 ? -allowed : allowed;
    axis.speed += std::clamp(want - axis.speed, -gain, gain);
    if (std::abs(left) <= gain && std::abs(axis.speed) <= gain) {
      axis.at = int64_t{target} * kScale;
      axis.speed = 0;
    } else {
      axis.at += axis.speed;
    }
    return static_cast<int>((axis.at + (axis.at < 0 ? -kScale / 2 : kScale / 2)) / kScale);
  }

  Axis yaw_, pitch_;
};

// The motors can be heard, so the ears and the head must know of each other.
struct Quiet {
  static inline std::atomic_bool turning{false}; // Set by the head.
  static inline std::atomic_bool hold{false};    // Somebody interrupted: listen first, move later.
};

struct Pace { int speed, acceleration; }; // Tenths of a degree per second (squared).
inline constexpr Pace pace(face::Mood mood) {
  switch (mood) {
    case face::Mood::listening: return {600, 3600};
    case face::Mood::oops:
    case face::Mood::alarm: return {700, 5000};
    case face::Mood::speaking: return {220, 900};
    default: return {260, 900};
  }
}

} // namespace stackchan::standalone::head
