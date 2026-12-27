#include "face_scene.hpp"
#include "mouth_level.hpp"

#include <cassert>
#include <vector>

using namespace stackchan::standalone;
using namespace stackchan::standalone::face;

int main() {
  ExpressionTail tail;
  assert(tail.show(Mood::speaking, RobotFace::happy, 100) == RobotFace::happy);
  assert(tail.show(Mood::listening, RobotFace::neutral, 800) == RobotFace::happy);
  assert(tail.show(Mood::calm, RobotFace::neutral, 1500) == RobotFace::neutral);
  assert(tail.show(Mood::speaking, RobotFace::surprised, 1600) == RobotFace::surprised);
  assert(tail.show(Mood::oops, RobotFace::neutral, 1650) == RobotFace::neutral);
  assert(tail.show(Mood::listening, RobotFace::neutral, 1660) == RobotFace::neutral);
  assert(tail.show(Mood::speaking, RobotFace::happy, 1800) == RobotFace::happy);
  assert(tail.show(Mood::speaking, RobotFace::thinking, 1900) == RobotFace::thinking);
  assert(tail.show(Mood::listening, RobotFace::neutral, 2000) == RobotFace::neutral);
  assert(tail.show(Mood::speaking, RobotFace::sad, 2200) == RobotFace::sad);
  assert(tail.show(Mood::alarm, RobotFace::neutral, 2210) == RobotFace::neutral);
  assert(tail.show(Mood::calm, RobotFace::neutral, 2220) == RobotFace::neutral);
  constexpr std::array moods{Mood::asleep, Mood::calm, Mood::listening, Mood::thinking,
                             Mood::speaking, Mood::oops, Mood::alarm};
  constexpr std::array feelings{RobotFace::neutral, RobotFace::happy, RobotFace::sad,
                                RobotFace::surprised, RobotFace::thinking};
  std::vector<Picture> stills;
  for (const auto mood : moods) {
    for (const auto feeling : feelings) {
      if (mood != Mood::speaking && feeling != RobotFace::neutral) continue;
      for (const uint8_t mouth : {0, 11, 12, 60, 100, 255}) {
        const Scene scene{mood, feeling, mouth};
        Picture before = draw(scene, 0, 0);
        for (uint32_t t = 0; t < 40'000; t += 50) {
          const auto now = draw(scene, t, t);
          assert(now.count == before.count && now.count <= now.shapes.size());
          for (const auto& shape : now.shapes) {
            if (shape.empty()) continue;
            // Everything stays on the glass, above the caption and below the clock.
            assert(shape.top() >= 26 && shape.bottom() <= kFaceRows);
            assert(std::min<int>(shape.x, shape.x + shape.w) >= 0);
            assert(std::max<int>(shape.x, shape.x + shape.w) <= kWidth);
          }
          // Redrawing only the reported rows must be enough.
          const auto dirty = changed_rows(before, now);
          for (std::size_t i = 0; i < now.shapes.size(); ++i) {
            if (now.shapes[i] == before.shapes[i]) continue;
            for (const auto& shape : {now.shapes[i], before.shapes[i]}) {
              if (shape.empty()) continue;
              bool covered = false;
              for (std::size_t b = 0; b < dirty.count; ++b)
                covered |= dirty.bands[b].first <= shape.top() && dirty.bands[b].end >= shape.bottom();
              assert(covered);
            }
          }
          for (std::size_t b = 1; b < dirty.count; ++b)
            assert(dirty.bands[b].first >= dirty.bands[b - 1].end);
          before = now;
        }
      }
      stills.push_back(draw({mood, feeling, 40}, 1000, 0));
    }
  }
  // Every state looks different.
  for (std::size_t a = 0; a < stills.size(); ++a)
    for (std::size_t b = a + 1; b < stills.size(); ++b) assert(!(stills[a].shapes == stills[b].shapes));
  assert(changed_rows(stills[0], stills[0]).count == 0);
  // Waiting is mostly still, so listening keeps the processor.
  unsigned moving = 0;
  const Scene calm{Mood::calm, RobotFace::neutral, 0};
  for (uint32_t t = 0; t < 19'000; t += 50)
    moving += changed_rows(draw(calm, t, t), draw(calm, t + 50, t + 50)).count != 0;
  assert(moving > 10 && moving < 60);

  // The mouth opens with the sound and closes after it.
  std::vector<int16_t> loud(240, -32768), silent(240, 0);
  assert(MouthLevel::read() == 0);
  MouthLevel::hear(loud);
  assert(MouthLevel::read() == 100);
  MouthLevel::hear(silent);
  assert(MouthLevel::read() < 100 && MouthLevel::read() > 50);
  for (int i = 0; i < 40; ++i) MouthLevel::hear(silent);
  assert(MouthLevel::read() == 0);
  MouthLevel::hear(loud);
  MouthLevel::rest();
  assert(MouthLevel::read() == 0);
}
