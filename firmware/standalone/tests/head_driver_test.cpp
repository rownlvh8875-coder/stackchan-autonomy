#include "head_driver.hpp"

#include <cassert>
#include <functional>
#include <vector>

using namespace stackchan::standalone;
using namespace stackchan::standalone::head;
using State = Driver::State;

// Two servos on one line. They follow at once unless a hand holds them.
struct Robot final : ServoPort {
  std::array<int, 2> at{460, 655};
  std::array<bool, 2> torque{};
  std::array<int, 2> biggest_step{};
  bool answers = true, held = false, line_ok = true;
  int temperature = 30, sends = 0, moves = 0;

  bool send(std::span<const uint8_t> p) override {
    if (!line_ok) return false;
    ++sends;
    const std::size_t i = p[2] - 1;
    assert(i < 2 && p[4] == servo::kWriteCommand && p.back() == servo::checksum(p.subspan(2, p.size() - 3)));
    if (p[5] == servo::kTorque) {
      torque[i] = p[6] != 0;
    } else {
      assert(p[5] == servo::kGoal);
      const int to = p[6] << 8 | p[7];
      assert(to >= 0 && to <= 1000);
      ++moves;
      if (torque[i] && !held) {
        biggest_step[i] = std::max(biggest_step[i], std::abs(to - at[i]));
        at[i] = to;
      }
    }
    return true;
  }
  std::size_t request(std::span<const uint8_t> p, std::span<uint8_t> out) override {
    if (!answers) return 0;
    const std::size_t i = p[2] - 1;
    std::vector<uint8_t> r{0xff, 0xff, p[2], 13, 0, uint8_t(at[i] >> 8), uint8_t(at[i]), 0, 0,
                           uint8_t(held ? 0x02 : 0x04), uint8_t(held ? 0xbc : 60), 72, uint8_t(temperature), 0, 0, 0};
    r.push_back(servo::checksum(std::span(r).subspan(2)));
    std::ranges::copy(r, out.begin());
    return r.size();
  }
};

static void run(Driver& d, Pose to, int ticks) {
  for (int i = 0; i < ticks; ++i) d.tick(to, pace(face::Mood::calm));
}

int main() {
  { // Moves gently, arrives, then lets the motors rest and stays silent.
    Robot robot;
    Driver d(robot, 460, 620);
    assert(d.state() == State::waking);
    run(d, {100, 170}, 300);
    assert(d.state() == State::resting && !robot.torque[0] && !robot.torque[1]);
    assert(robot.at[0] == counts(460, 100) && robot.at[1] == counts(620, 170));
    assert(robot.biggest_step[0] <= 3 && robot.biggest_step[1] <= 3);
    assert(d.highest_load() == 60 && d.lowest_voltage() == 72);
    const int before = robot.sends;
    run(d, {100, 170}, 500);
    assert(robot.sends == before);
    // Turned by hand while loose: starts again from where it really is.
    robot.at = {900, 700};
    robot.biggest_step = {};
    run(d, kHome, 1000);
    assert(robot.at[0] == 460 && robot.biggest_step[0] <= 3 && robot.biggest_step[1] <= 3);
  }
  { // Servos that never answer: gives up without ever switching a motor on.
    Robot robot;
    robot.answers = false;
    Driver d(robot, 460, 620);
    run(d, kHome, 2000);
    assert(d.state() == State::no_answer && !robot.moves && !robot.torque[0]);
  }
  const auto stops = [](const std::function<void(Robot&)>& trouble, State why) {
    Robot robot;
    Driver d(robot, 460, 620);
    run(d, {200, 200}, 10);
    assert(d.state() == State::moving && robot.torque[0]);
    trouble(robot);
    run(d, {200, 200}, 300);
    assert(d.state() == why && d.failed());
    robot = {};
    run(d, kHome, 500); // Never moves again.
    assert(!robot.sends);
  };
  stops([](Robot& r) { r.held = true; }, State::blocked);
  stops([](Robot& r) { r.temperature = 70; }, State::hot);
  stops([](Robot& r) { r.answers = false; }, State::no_answer);
  stops([](Robot& r) { r.line_ok = false; }, State::port_failed);
}
