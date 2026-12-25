// SPDX-License-Identifier: MIT
#include "k151_face_task.hpp"

#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>

namespace stackchan::standalone {
namespace {
constexpr uint32_t kStackBytes = 10 * 1024; // In PSRAM: internal memory is short during a call.
constexpr int kStopWaitMs = 1000;
}

bool K151FaceTask::start(Step step, void* context, uint32_t period_ms, const char* name) {
  if (handle_ || !step) return false;
  step_ = step;
  context_ = context;
  period_ms_ = period_ms;
  stopping_.store(false);
  finished_.store(false);
  TaskHandle_t created = nullptr;
  if (xTaskCreatePinnedToCoreWithCaps(entry, name, kStackBytes, this, tskIDLE_PRIORITY + 1, &created, 1,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) return false;
  handle_ = created;
  return true;
}

void K151FaceTask::entry(void* self) {
  auto& task = *static_cast<K151FaceTask*>(self);
  auto due = xTaskGetTickCount();
  while (!task.stopping_.load() && task.step_(task.context_)) {
    // Even steps, but always let the idle task run after a long one.
    if (!xTaskDelayUntil(&due, pdMS_TO_TICKS(task.period_ms_))) {
      vTaskDelay(1);
      due = xTaskGetTickCount();
    }
  }
  task.finished_.store(true);
  vTaskSuspend(nullptr); // The owner frees the external stack.
}

bool K151FaceTask::stop() {
  if (!handle_) return true;
  stopping_.store(true);
  for (int waited = 0; !finished_.load(); ++waited) {
    if (waited >= kStopWaitMs) return false;
    vTaskDelay(pdMS_TO_TICKS(1));
  }
  // Give it time to reach the suspend call on the other core.
  while (eTaskGetState(static_cast<TaskHandle_t>(handle_)) != eSuspended) vTaskDelay(pdMS_TO_TICKS(1));
  vTaskDeleteWithCaps(static_cast<TaskHandle_t>(handle_));
  handle_ = nullptr;
  return true;
}

} // namespace stackchan::standalone
