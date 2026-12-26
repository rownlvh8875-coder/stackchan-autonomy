// SPDX-License-Identifier: MIT
#include "k151_wake_task.hpp"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace stackchan::standalone {
namespace {
constexpr uint32_t kStackBytes = 8 * 1024;
constexpr int kStopWaitMs = 2000;
constexpr UBaseType_t kPriority = tskIDLE_PRIORITY + 1;
}

bool K151WakeTask::start(Step step, void* context) {
  if (handle_ || !step) return false;
  step_ = step;
  context_ = context;
  stopping_.store(false);
  finished_.store(false);
  TaskHandle_t created = nullptr;
  // The same core as the owner: the other one draws the face.
  if (xTaskCreatePinnedToCore(entry, "robot_name", kStackBytes, this, kPriority, &created,
                              xPortGetCoreID()) != pdPASS) return false;
  handle_ = created;
  owner_priority_ = uxTaskPriorityGet(nullptr);
  if (owner_priority_ <= kPriority) vTaskPrioritySet(nullptr, kPriority + 1);
  return true;
}

void K151WakeTask::wake() {
  if (handle_) xTaskNotifyGive(static_cast<TaskHandle_t>(handle_));
}

void K151WakeTask::entry(void* self) {
  auto& task = *static_cast<K151WakeTask*>(self);
  while (!task.stopping_.load()) {
    (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    while (!task.stopping_.load() && task.step_(task.context_)) {}
  }
  task.finished_.store(true);
  vTaskSuspend(nullptr); // The owner deletes it.
}

bool K151WakeTask::stop() {
  if (!handle_) return true;
  stopping_.store(true);
  wake();
  for (int waited = 0; !finished_.load(); ++waited) {
    if (waited >= kStopWaitMs) return false;
    vTaskDelay(pdMS_TO_TICKS(1));
  }
  while (eTaskGetState(static_cast<TaskHandle_t>(handle_)) != eSuspended) vTaskDelay(pdMS_TO_TICKS(1));
  vTaskDelete(static_cast<TaskHandle_t>(handle_));
  handle_ = nullptr;
  vTaskPrioritySet(nullptr, owner_priority_);
  return true;
}

} // namespace stackchan::standalone
