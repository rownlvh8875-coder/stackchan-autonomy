// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstdint>

namespace stackchan::standalone {

// Repeats one short step on core 1 until it is stopped or a step fails. The face
// uses one, and while it runs only that task may use LVGL and the display's SPI
// bus. The head motors use another.
class K151FaceTask final {
 public:
  using Step = bool (*)(void* context);
  K151FaceTask() = default;
  K151FaceTask(const K151FaceTask&) = delete;
  K151FaceTask& operator=(const K151FaceTask&) = delete;
  ~K151FaceTask() { (void)stop(); }

  bool start(Step step, void* context, uint32_t period_ms = 50, const char* name = "face");
  // Waits for the current step. False means the task may still be drawing.
  bool stop();
  bool running() const { return handle_ != nullptr; }

 private:
  static void entry(void* self);
  Step step_ = nullptr;
  void* context_ = nullptr;
  uint32_t period_ms_ = 50;
  void* handle_ = nullptr;
  std::atomic_bool stopping_{false};
  std::atomic_bool finished_{false};
};

} // namespace stackchan::standalone
