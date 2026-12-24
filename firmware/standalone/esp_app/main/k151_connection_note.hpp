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
// The ESP32-S3 USB pins sit close to the 2.4 GHz radio. While active, the port is
// off the bus and the PC sees the robot unplugged. Power is not affected.
class RadioQuiet final {
 public:
  explicit RadioQuiet(bool active);
  ~RadioQuiet();
  RadioQuiet(const RadioQuiet&) = delete;
  RadioQuiet& operator=(const RadioQuiet&) = delete;

 private:
  bool active_;
};
} // namespace stackchan::standalone
