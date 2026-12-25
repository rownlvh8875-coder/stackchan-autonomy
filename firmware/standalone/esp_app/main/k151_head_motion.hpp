// SPDX-License-Identifier: MIT
#pragma once

#include "head_driver.hpp"
#include "k151_face_task.hpp"
#include "k151_voice_status.hpp"

#include <atomic>
#include <driver/i2c_master.h>
#include <optional>

namespace stackchan::standalone {

// Small head movements that follow the conversation. Optional: if the motors do
// not answer or meet resistance, the robot goes on talking without them.
class K151HeadMotion final : private head::ServoPort {
 public:
  explicit K151HeadMotion(const std::atomic_bool& stop) : stop_(stop) {}
  K151HeadMotion(const K151HeadMotion&) = delete;
  K151HeadMotion& operator=(const K151HeadMotion&) = delete;
  ~K151HeadMotion() { (void)stop(); }

  // Board owner task, with the registered board bus. Switches the motor supply
  // on and starts the movement task. The bus must outlive this object.
  bool start(i2c_master_bus_handle_t bus);
  void show(K151VoiceStatus status, RobotFace face) {
    wanted_.store(static_cast<uint32_t>(status) | static_cast<uint32_t>(face) << 8U);
  }
  // Loosens the motors, ends the task and switches the supply off again.
  bool stop();

 private:
  bool send(std::span<const uint8_t> bytes) override;
  std::size_t request(std::span<const uint8_t> bytes, std::span<uint8_t> reply) override;
  bool set_supply(bool on);
  bool step();
  static bool task_step(void* self);

  const std::atomic_bool& stop_;
  std::atomic<uint32_t> wanted_{0};
  i2c_master_dev_handle_t switch_ = nullptr;
  bool line_open_ = false;
  std::optional<head::Driver> driver_;
  face::Mood mood_ = face::Mood::asleep;
  uint32_t mood_since_ms_ = 0;
  uint32_t supply_on_ms_ = 0;
  K151FaceTask task_;
};

} // namespace stackchan::standalone
