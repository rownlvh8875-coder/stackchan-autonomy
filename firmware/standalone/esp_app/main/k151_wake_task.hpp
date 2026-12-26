// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>

namespace stackchan::standalone {

// Runs the name recognizer beside the owner task. One step can take 100 ms and
// the microphone driver keeps only 50 ms, so the owner must not wait for it.
class K151WakeTask final {
 public:
  using Step = bool (*)(void*); // Returns true while there is more to do.
  K151WakeTask() = default;
  K151WakeTask(const K151WakeTask&) = delete;
  K151WakeTask& operator=(const K151WakeTask&) = delete;
  ~K151WakeTask() { (void)stop(); }

  // Called on the owner task, which runs before this one until stop().
  bool start(Step step, void* context);
  void wake();
  // False if the last step did not end; its data must then stay alive.
  bool stop();

 private:
  static void entry(void* self);
  Step step_ = nullptr;
  void* context_ = nullptr;
  void* handle_ = nullptr;
  unsigned owner_priority_ = 0;
  std::atomic_bool stopping_{false}, finished_{false};
};

} // namespace stackchan::standalone
