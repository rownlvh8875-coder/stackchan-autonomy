// SPDX-License-Identifier: MIT
#include "k151_live_task.hpp"

#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>

namespace stackchan::standalone {
namespace {
// In PSRAM: internal memory is short during a call. This task never writes flash.
constexpr uint32_t kStackBytes = 16 * 1024;
constexpr uint32_t kCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
constexpr int kIdleMs = 10;
constexpr int kStopWaitMs = 25'000; // Three connection attempts.
}

bool K151LiveTask::start(Step step, void* context) {
  if (handle_ || !step) return false;
  step_ = step;
  context_ = context;
  stopping_.store(false);
  finished_.store(false);
  TaskHandle_t created = nullptr;
  // Above the face, on its core: the owner's core also runs Wi-Fi.
  if (xTaskCreatePinnedToCoreWithCaps(entry, "live_talk", kStackBytes, this, tskIDLE_PRIORITY + 2, &created, 1,
                                      kCaps) != pdPASS) return false;
  handle_ = created;
  return true;
}

void K151LiveTask::entry(void* self) {
  auto& task = *static_cast<K151LiveTask*>(self);
  while (!task.stopping_.load())
    vTaskDelay(pdMS_TO_TICKS(task.step_(task.context_) ? 1 : kIdleMs));
  task.finished_.store(true);
  vTaskSuspend(nullptr); // The owner frees the external stack.
}

bool K151LiveTask::stop() {
  if (!handle_) return true;
  stopping_.store(true);
  for (int waited = 0; !finished_.load(); ++waited) {
    if (waited >= kStopWaitMs) return false;
    vTaskDelay(pdMS_TO_TICKS(1));
  }
  while (eTaskGetState(static_cast<TaskHandle_t>(handle_)) != eSuspended) vTaskDelay(pdMS_TO_TICKS(1));
  vTaskDeleteWithCaps(static_cast<TaskHandle_t>(handle_));
  handle_ = nullptr;
  return true;
}

} // namespace stackchan::standalone
