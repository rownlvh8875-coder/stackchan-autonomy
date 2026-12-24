// SPDX-License-Identifier: MIT
#include "k151_connection_note.hpp"

#include "turn_trace.hpp"
#include <algorithm>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <esp_tls.h>
#include <esp_wifi.h>
#include <hal/usb_serial_jtag_ll.h>
#include <lwip/netdb.h>
#include <utility>

namespace stackchan::standalone {
using Part = TurnTrace::Part;

uint32_t elapsed_ms_since(int64_t start_us) {
  return static_cast<uint32_t>(
      std::clamp<int64_t>((esp_timer_get_time() - start_us) / 1000, 0, UINT32_MAX));
}

RadioQuiet::RadioQuiet(bool active) : active_(active) {
  TurnTrace::set(Part::usb_quiet, active_);
  if (active_) usb_serial_jtag_ll_phy_enable_pad(false);
}
RadioQuiet::~RadioQuiet() {
  if (active_) usb_serial_jtag_ll_phy_enable_pad(true);
}

void prepare_connection(const char* host) {
  for (const auto part : {Part::tls, Part::mbedtls, Part::cert, Part::sock, Part::connect_ms,
                          Part::connected, Part::attempts, Part::sent}) TurnTrace::set(part, 0);
  multi_heap_info_t heap{};
  heap_caps_get_info(&heap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  TurnTrace::set(Part::heap_free, static_cast<uint32_t>(heap.total_free_bytes));
  TurnTrace::set(Part::heap_largest, static_cast<uint32_t>(heap.largest_free_block));
  int signal = 0;
  const bool known = esp_wifi_sta_get_rssi(&signal) == ESP_OK && signal < 0;
  TurnTrace::set(Part::signal, known ? static_cast<uint32_t>(-signal) : 0);
  const auto start = esp_timer_get_time();
  addrinfo hints{};
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  if (getaddrinfo(host, nullptr, &hints, &found) == 0 && found) freeaddrinfo(found);
  TurnTrace::set(Part::lookup_ms, elapsed_ms_since(start));
}

void note_connection_error(void* data) {
  const auto handle = static_cast<esp_tls_error_handle_t>(data);
  if (!handle) return;
  for (const auto& [part, type] : {
           std::pair{Part::tls, ESP_TLS_ERR_TYPE_ESP},
           std::pair{Part::mbedtls, ESP_TLS_ERR_TYPE_MBEDTLS},
           std::pair{Part::cert, ESP_TLS_ERR_TYPE_MBEDTLS_CERT_FLAGS},
           std::pair{Part::sock, ESP_TLS_ERR_TYPE_SYSTEM}}) {
    int code = 0;
    if (esp_tls_get_and_clear_error_type(handle, type, &code) == ESP_OK && code != 0)
      TurnTrace::set(part, static_cast<uint32_t>(code < 0 ? -code : code));
  }
}
} // namespace stackchan::standalone
