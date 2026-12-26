#include "touch_again.hpp"
#undef NDEBUG
#include <cassert>

using namespace stackchan::standalone;

int main() {
  TouchAgain again;
  // The finger that stopped the robot stays on the glass, then lifts.
  for (int i = 0; i < 200; ++i) assert(!again.sample(1));
  for (int i = 0; i < 9; ++i) assert(!again.sample(0));
  assert(!again.sample(1) && !again.sample(1) && !again.sample(1)); // Lifted too briefly.
  for (int i = 0; i < 40; ++i) assert(!again.sample(0));
  assert(!again.sample(1) && !again.sample(0) && !again.sample(1) && !again.sample(1)); // A brush.
  assert(!again.sample(-1) && !again.sample(15)); // A bad reading is not a finger.
  assert(!again.sample(1) && !again.sample(1) && again.sample(1));
  // A sensor that never answers never starts the robot.
  TouchAgain dead;
  for (int i = 0; i < 1000; ++i) assert(!dead.sample(-1));

  LoopWatch watch;
  uint32_t rounds = 0;
  for (int i = 0; i < 100; ++i) assert(!watch.stuck(++rounds));
  for (unsigned i = 1; i < LoopWatch::kChecks; ++i) assert(!watch.stuck(rounds));
  assert(!watch.stuck(++rounds)); // It moved again just in time.
  for (unsigned i = 1; i < LoopWatch::kChecks; ++i) assert(!watch.stuck(rounds));
  assert(watch.stuck(rounds));
}
