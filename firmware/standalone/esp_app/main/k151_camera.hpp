// SPDX-License-Identifier: MIT
// The robot's eye: one picture when the owner asks for it. The camera is off
// before and after. The picture is neither shown nor stored on the robot.
#pragma once

#include <atomic>
#include <cstdint>
#include <driver/i2c_master.h>
#include <vector>

namespace stackchan::standalone {

// Numbers about the last picture, for the USB report. Never the picture.
struct LookTrace {
  enum class Step : uint32_t { none, sensor, controller, memory, frame, encode, done, dark };
  static inline std::atomic<uint32_t> step{0}, took_ms{0}, frames{0}, bright{0}, spread{0}, blue{0}, red{0},
      bytes{0}, attempts{0};
};

// Owner task only: it uses the board bus, and takes about a second. Returns a
// 640x480 JPEG, or nothing.
std::vector<uint8_t> k151_take_picture(i2c_master_bus_handle_t bus, const std::atomic_bool& stop);

} // namespace stackchan::standalone
