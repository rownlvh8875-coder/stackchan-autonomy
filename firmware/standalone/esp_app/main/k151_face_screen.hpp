// SPDX-License-Identifier: MIT
#pragma once

#include "face_scene.hpp"
#include "k151_face_task.hpp"
#include "k151_voice_status.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <lvgl.h>

namespace stackchan::standalone {

class K151LcdPanel;

// Full-screen face with one Korean caption, one small hint and the time.
// It shows only the local state below. Questions, answers, names of networks
// and keys never reach this class.
class K151FaceScreen final {
 public:
  explicit K151FaceScreen(const std::atomic_bool& stop) : stop_(stop) {}
  K151FaceScreen(const K151FaceScreen&) = delete;
  K151FaceScreen& operator=(const K151FaceScreen&) = delete;

  // The first call draws the whole screen before it returns. Later calls only
  // hand the state to the drawing task and never wait for the display.
  bool show(K151LcdPanel& panel, K151VoiceStatus status, uint32_t wait_seconds, RobotFace face);
  // Ends the drawing task and leaves one still picture. The texts are copied.
  bool notice(K151LcdPanel& panel, face::Mood mood, const char* caption, const char* hint);
  // Shown as the hint from now on, in place of the way to stop.
  void setup_saved() { saved_.store(true); }
  bool close();
  bool open() const { return canvas_ != nullptr; }

  static const char* caption(K151VoiceStatus status);
  static face::Mood mood(K151VoiceStatus status);

 private:
  friend struct K151FaceScreenProbe; // Host tests only.
  bool create(K151LcdPanel& panel);
  bool step(uint32_t now_ms);
  bool draw_all();
  void read_clock();
  static bool task_step(void* self);
  static void on_draw(lv_event_t* event);

  const std::atomic_bool& stop_;
  K151LcdPanel* panel_ = nullptr;
  lv_obj_t* canvas_ = nullptr;
  K151FaceTask task_;
  // Status, face and wait in one word, so the task never sees half a change.
  std::atomic<uint32_t> wanted_{0};
  std::atomic_bool saved_{false};
  std::atomic_bool failed_{false};

  // Used by the drawing task, or by the owner while no task runs.
  uint32_t shown_ = UINT32_MAX;
  uint32_t mood_since_ms_ = 0;
  bool shown_saved_ = false;
  face::ExpressionTail expression_;
  face::Scene scene_;
  face::Picture picture_;
  std::array<char, 80> caption_{};
  std::array<char, 80> hint_{};
  std::array<char, 8> clock_{};
};

} // namespace stackchan::standalone
