// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>

namespace stackchan::standalone {

// Runs one conversation's network work beside the owner task, which must keep
// the microphone and the loudspeaker supplied.
class K151LiveTask final {
 public:
  using Step = bool (*)(void*); // False when there is nothing to do for now.
  K151LiveTask() = default;
  K151LiveTask(const K151LiveTask&) = delete;
  K151LiveTask& operator=(const K151LiveTask&) = delete;
  ~K151LiveTask() { (void)stop(); }
  bool start(Step step, void* context);
  // False if the last step did not end; its data must then stay alive.
  bool stop();

 private:
  static void entry(void* self);
  Step step_ = nullptr;
  void* context_ = nullptr;
  void* handle_ = nullptr;
  std::atomic_bool stopping_{false}, finished_{false};
};

} // namespace stackchan::standalone
