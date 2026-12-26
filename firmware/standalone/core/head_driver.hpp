// SPDX-License-Identifier: MIT
// Drives the two head servos over one serial line. No device access here: the
// caller gives a port and calls tick() every 20 ms from one task.
#pragma once

#include "head_motion.hpp"
#include "servo_wire.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <span>

namespace stackchan::standalone::head {

class ServoPort {
 public:
  virtual ~ServoPort() = default;
  virtual bool send(std::span<const uint8_t> bytes) = 0;
  // Drops old input, sends the request and returns what arrived within a few ms.
  virtual std::size_t request(std::span<const uint8_t> bytes, std::span<uint8_t> reply) = 0;
};

class Driver {
 public:
  // The first bad event ends all movement until the next start.
  enum class State : uint8_t { waking = 1, resting, moving, no_answer, blocked, hot, port_failed };

  Driver(ServoPort& port, int yaw_zero, int pitch_zero) : port_(port), zero_{yaw_zero, pitch_zero} {}
  State state() const { return state_; }
  bool failed() const { return state_ > State::moving; }
  bool turning() const { return state_ == State::moving && !follower_.resting(); }
  Pose target() const { return target_; }
  int highest_load() const { return highest_load_; }
  int lowest_voltage() const { return lowest_voltage_; }
  std::array<int, 2> seen() const { return seen_; }

  void tick(Pose to, Pace pace) {
    if (failed()) return;
    ++ticks_;
    if (state_ != State::moving) {
      if (to == target_ && state_ == State::resting) return;
      // The head may have been turned by hand while the motors were loose.
      if (state_ == State::resting || ticks_ % 5 == 0) begin(to);
      if (state_ != State::moving) return;
    }
    target_ = to;
    const auto pose = follower_.step(to, pace.speed, pace.acceleration);
    sent_ = {counts(zero_[0], pose.yaw), counts(zero_[1], pose.pitch)};
    for (std::size_t i = 0; i < 2; ++i)
      if (!port_.send(servo::go(id(i), static_cast<uint16_t>(sent_[i]), Follower::kStepMs).view()))
        return fail(State::port_failed);
    if (ticks_ % 5 == 0) check(ticks_ / 5 % 2);
    if (failed()) return;
    still_ = follower_.resting() ? still_ + 1 : 0;
    if (still_ >= kHoldTicks) rest();
  }

  // Loosens both motors. Safe to call in any state.
  void relax() {
    for (std::size_t i = 0; i < 2; ++i) (void)port_.send(servo::torque(id(i), false).view());
  }

 private:
  static constexpr int kHoldTicks = 20;      // 0.4 s at the target before the motors go loose.
  static constexpr int kWakeTries = 20;      // About 2 s for the servos to start.
  static constexpr int kBlockedLoad = 650;   // The factory firmware's stall limit, of 1000.
  static constexpr int kBlockedChecks = 3;   // At least 0.4 s without movement.
  static constexpr int kHotDegrees = 65;
  static constexpr uint8_t id(std::size_t i) { return i == 0 ? servo::kYawId : servo::kPitchId; }

  bool look(std::size_t i, servo::Feedback& f) {
    std::array<uint8_t, 40> line{};
    const auto size = port_.request(servo::ask(id(i)).view(), line);
    const auto got = servo::feedback(std::span(line).first(size), id(i));
    if (!got || got->position < 0 || got->position > kCounts) return false;
    f = *got;
    seen_[i] = f.position;
    if (f.voltage > 0) lowest_voltage_ = std::min(lowest_voltage_, f.voltage);
    return true;
  }

  void begin(Pose to) {
    servo::Feedback yaw, pitch;
    if (!look(0, yaw) || !look(1, pitch)) {
      if (++tries_ >= kWakeTries) fail(State::no_answer);
      return;
    }
    tries_ = 0;
    follower_.start({angle(zero_[0], yaw.position), angle(zero_[1], pitch.position)});
    // Hold the present place first, so that switching on never makes it jump.
    const std::array<int, 2> here{yaw.position, pitch.position};
    for (std::size_t i = 0; i < 2; ++i)
      if (!port_.send(servo::go(id(i), static_cast<uint16_t>(here[i]), 0).view()) ||
          !port_.send(servo::torque(id(i), true).view())) return fail(State::port_failed);
    target_ = to;
    still_ = 0;
    stuck_ = {};
    missing_ = 0;
    before_ = here;
    state_ = State::moving;
  }

  void check(std::size_t i) {
    servo::Feedback f;
    if (!look(i, f)) {
      if (++missing_ >= 10) fail(State::no_answer);
      return;
    }
    missing_ = 0;
    highest_load_ = std::max(highest_load_, f.load);
    if (f.temperature >= kHotDegrees) return fail(State::hot);
    const bool held = std::abs(sent_[i] - f.position) >= 8 && std::abs(f.position - before_[i]) <= 1 &&
                      f.load >= kBlockedLoad;
    stuck_[i] = held ? stuck_[i] + 1 : 0;
    before_[i] = f.position;
    if (stuck_[i] >= kBlockedChecks) fail(State::blocked);
  }

  void rest() {
    relax();
    state_ = State::resting;
  }
  void fail(State why) {
    state_ = why;
    relax();
  }

  ServoPort& port_;
  const std::array<int, 2> zero_;
  Follower follower_;
  State state_ = State::waking;
  Pose target_{};
  std::array<int, 2> sent_{}, seen_{}, before_{}, stuck_{};
  int still_ = 0, tries_ = 0, missing_ = 0;
  int highest_load_ = 0, lowest_voltage_ = 999;
  uint32_t ticks_ = 0;
};

} // namespace stackchan::standalone::head
