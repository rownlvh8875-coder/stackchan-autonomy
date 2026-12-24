// SPDX-License-Identifier: MIT
// Records why a cloud connection failed, as numbers in TurnTrace.
#pragma once

#include <cstdint>

namespace stackchan::standalone {
// Looks the name up first: lwIP keeps the answer, so the connection reuses it and
// a slow name server is not mistaken for a slow OpenAI server. Also notes the
// internal heap and Wi-Fi signal at that moment.
void prepare_connection(const char* host);
// Takes the transport's ESP-TLS error handle, or null.
void note_connection_error(void* handle);
uint32_t elapsed_ms_since(int64_t start_us);
// Whether a full-quality answer might not arrive in time over this Wi-Fi link.
bool link_is_weak();

// Small echo requests to the home router, twice a second, to tell a bad radio link
// from a slow internet. Safe to call repeatedly; does nothing once running.
void start_link_probe();
// Keeps the radio quiet while the amplifier starts and notes the power supply.
// The next start resumes the probe.
void pause_link_probe();
// Stores the echo results since the last call in the busy_* parts.
void note_link_after_turn();
} // namespace stackchan::standalone
