// SPDX-License-Identifier: MIT
#pragma once
#ifdef STACKCHAN_K151_LAN_DIAG
#include "k151_voice_status.hpp"
#include <atomic>
#include <cstdint>
namespace stackchan::standalone::lan {
void start(const std::atomic_bool& admitted, const std::atomic_bool& stop);
void stop();
void status(K151VoiceStatus value);
void snapshot();
uint32_t station_ip();
}
#endif
