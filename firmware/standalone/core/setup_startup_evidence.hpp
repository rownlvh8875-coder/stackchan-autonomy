// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <functional>

namespace stackchan::standalone {

// Numeric values are part of the private KSD1 diagnostic record.
enum class SetupStartupLcd : uint8_t {
  not_shown, checking_head_sensor, keep_head_clear, ready_for_touch,
  touch_seen_holding, hold_accepted_lift, hello_queued
};

enum class SetupHelloQueue : uint8_t { not_attempted, uncertain, rejected, queued };

struct SetupStartupEvidence {
  SetupStartupLcd last_lcd = SetupStartupLcd::not_shown;
  SetupHelloQueue hello_queue = SetupHelloQueue::not_attempted;
  bool lcd_complete = true;
  bool operator==(const SetupStartupEvidence&) const = default;
};

using SetupStartupObserver = std::function<void(SetupStartupEvidence)>;

}  // namespace stackchan::standalone
