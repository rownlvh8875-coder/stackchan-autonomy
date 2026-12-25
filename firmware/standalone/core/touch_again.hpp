// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

namespace stackchan::standalone {

// After the screen was touched to stop the robot, one more separate touch means
// "start again". The finger that stopped it must be lifted first.
class TouchAgain {
 public:
  static constexpr unsigned kSampleMs = 50;
  // Contacts on the glass, or a negative number when the sensor did not answer.
  bool sample(int contacts) {
    if (contacts < 0 || contacts > 2) { // No finger reports more than two contacts.
      touched_ = 0;
      return false;
    }
    if (contacts == 0) {
      touched_ = 0;
      if (clear_ < kClear) ++clear_;
      return false;
    }
    if (clear_ < kClear) {
      clear_ = 0;
      return false;
    }
    return ++touched_ >= kTouched;
  }

 private:
  static constexpr unsigned kClear = 10, kTouched = 3; // 0.5 s without and 0.15 s with a finger.
  unsigned clear_ = 0, touched_ = 0;
};

// Notices when the main loop has stopped going round.
class LoopWatch {
 public:
  static constexpr unsigned kCheckSeconds = 30, kChecks = 10; // Five minutes; a question takes far less.
  // One check with the loop's own counter. True when the robot should restart.
  bool stuck(uint32_t rounds) {
    same_ = rounds == last_ ? same_ + 1 : 0;
    last_ = rounds;
    return same_ >= kChecks;
  }

 private:
  uint32_t last_ = 0;
  unsigned same_ = 0;
};

} // namespace stackchan::standalone
