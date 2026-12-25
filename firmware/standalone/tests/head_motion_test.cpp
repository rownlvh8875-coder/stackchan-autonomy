#include "head_motion.hpp"
#include "servo_wire.hpp"

#include <cassert>
#include <vector>

using namespace stackchan::standalone;
using namespace stackchan::standalone::head;

static void packets() {
  // Checked by hand against the vendor's packet format.
  const auto on = servo::torque(1, true);
  const std::vector<uint8_t> expected{0xff, 0xff, 1, 4, 3, 40, 1, 0xce};
  assert(std::ranges::equal(on.view(), expected));
  const auto go = servo::go(2, 620, 20);
  const std::vector<uint8_t> position{0xff, 0xff, 2, 9, 3, 42, 0x02, 0x6c, 0, 20, 0, 0, 0x45};
  assert(std::ranges::equal(go.view(), position));
  const auto ask = servo::ask(1);
  assert(ask.size == 8 && ask.bytes[4] == 2 && ask.bytes[5] == 56 && ask.bytes[6] == servo::kFeedbackBytes);

  std::vector<uint8_t> line{0xff, 0xff, 1, 13, 0, 0x01, 0xcc, 0, 0, 0x04, 0x64, 74, 31, 0, 0, 1};
  line.push_back(servo::checksum(std::span(line).subspan(2)));
  auto noisy = std::vector<uint8_t>{0xff, 0x00};
  noisy.insert(noisy.end(), ask.view().begin(), ask.view().end()); // An echo of the request.
  noisy.insert(noisy.end(), line.begin(), line.end());
  for (const auto& bytes : {line, noisy}) {
    const auto f = servo::feedback(bytes, 1);
    assert(f && f->position == 460 && f->load == 100 && f->voltage == 74 && f->temperature == 31);
    assert(!servo::feedback(bytes, 2));
  }
  for (std::size_t i = 0; i < line.size(); ++i) {
    auto bad = line;
    bad[i] ^= 0x10;
    assert(!servo::feedback(bad, 1));
    assert(!servo::feedback(std::span(line).first(i), 1));
  }
}

int main() {
  packets();
  constexpr std::array moods{face::Mood::asleep, face::Mood::calm, face::Mood::listening, face::Mood::thinking,
                             face::Mood::speaking, face::Mood::oops, face::Mood::alarm};
  constexpr std::array feelings{RobotFace::neutral, RobotFace::happy, RobotFace::sad,
                                RobotFace::surprised, RobotFace::thinking};
  assert(counts(460, 0) == 460 && counts(460, 100) == 492 && counts(0, -100) == 0 && counts(990, 900) == 1000);
  assert(angle(460, counts(460, 200)) == 200);

  for (const auto mood : moods)
    for (const auto feeling : feelings)
      for (uint32_t t = 0; t < 100'000; t += 50) {
        const auto pose = wanted(mood, feeling, t, t);
        assert(pose == limited(pose)); // No plan leans on the limiter.
      }
  // Still while it records: one target for as long as it listens.
  for (uint32_t t = 0; t < 20'000; t += 100)
    assert(wanted(face::Mood::listening, RobotFace::neutral, t, t) ==
           wanted(face::Mood::listening, RobotFace::neutral, 0, 0));

  // Any order of states, from any place the head was left in by hand.
  for (const Pose from : {Pose{-1280, 30}, Pose{1280, 870}, Pose{0, 0}}) {
    Follower follower;
    follower.start(from);
    Pose last = from;
    int last_yaw_step = 0;
    unsigned moving = 0;
    for (unsigned n = 0; n < 30'000; ++n) {
      const uint32_t t = n * Follower::kStepMs, since = t % 6000;
      const auto mood = moods[t / 6000 % moods.size()];
      const auto rate = pace(mood);
      const auto pose = follower.step(wanted(mood, feelings[t / 42'000 % feelings.size()], t, since),
                                      rate.speed, rate.acceleration);
      const int yaw = pose.yaw - last.yaw, pitch = pose.pitch - last.pitch;
      assert(std::abs(yaw) <= 15 && std::abs(pitch) <= 15); // At most 70 degrees per second.
      assert(std::abs(yaw - last_yaw_step) <= 4);           // No jerk.
      moving += !follower.resting();
      last_yaw_step = yaw;
      last = pose;
    }
    assert(last == limited(last) && moving > 1000);
  }

  // It arrives, stays there and never overshoots.
  Follower follower;
  follower.start({0, 110});
  Pose pose{};
  for (int i = 0; i < 200; ++i) {
    pose = follower.step({150, 40}, 260, 900);
    assert(pose.yaw <= 150 && pose.pitch >= 40);
  }
  assert((pose == Pose{150, 40}) && follower.resting());
}
