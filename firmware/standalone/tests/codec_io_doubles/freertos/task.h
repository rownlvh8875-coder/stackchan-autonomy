// SPDX-License-Identifier: MIT
#pragma once
void vTaskDelay(unsigned ticks);
#define configMAX_PRIORITIES 25
unsigned uxTaskPriorityGet(void* task);
void vTaskPrioritySet(void* task, unsigned priority);
