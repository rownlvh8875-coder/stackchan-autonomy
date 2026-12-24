// SPDX-License-Identifier: MIT
#include "k151_connection_note.hpp"
#include "k151_board_setup.hpp"

#include "turn_trace.hpp"
#include <algorithm>
#include <driver/i2c_master.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <esp_tls.h>
#include <esp_wifi.h>
#include <esp_netif.h>
#include <lwip/netdb.h>
#include <ping/ping_sock.h>
#include <array>
#include <initializer_list>
#include <atomic>
#include <utility>

namespace stackchan::standalone {
using Part = TurnTrace::Part;
namespace {
std::atomic<uint32_t> echo_sent{0}, echo_got{0}, echo_ms{0};
esp_ping_handle_t probe = nullptr;
std::atomic_bool paused{false};

void on_echo(esp_ping_handle_t session, void*) {
  uint32_t took = 0;
  (void)esp_ping_get_profile(session, ESP_PING_PROF_TIMEGAP, &took, sizeof(took));
  ++echo_sent;
  ++echo_got;
  echo_ms += took;
}
void on_lost(esp_ping_handle_t, void*) { ++echo_sent; }

// Reads only. AXP2101 ADC values are high byte first, 1 mV per step.
void note_power() {
  i2c_master_bus_handle_t bus = nullptr;
  for (int port = 0; port < I2C_NUM_MAX && !bus; ++port)
    if (i2c_master_get_bus_handle(static_cast<i2c_port_num_t>(port), &bus) != ESP_OK) bus = nullptr;
  i2c_master_dev_handle_t chip = nullptr;
  i2c_device_config_t config{};
  config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  config.device_address = 0x34;
  config.scl_speed_hz = 100000;
  if (!bus || i2c_master_bus_add_device(bus, &config, &chip) != ESP_OK) return;
  const auto read = [&](uint8_t reg, unsigned bytes) -> uint32_t {
    std::array<uint8_t, 2> data{};
    if (i2c_master_transmit_receive(chip, &reg, 1, data.data(), bytes, 10) != ESP_OK) return 0;
    return bytes == 1 ? data[0] : (static_cast<uint32_t>(data[0]) << 8 | data[1]) & 0x3fffU;
  };
  // Indexes follow kBoardSettings.
  const auto& was = board_setup_before();
  const auto pack = [&](std::initializer_list<unsigned> entries) {
    uint32_t packed = 0;
    for (const auto entry : entries) packed = packed << 8 | was[entry];
    return packed;
  };
  TurnTrace::set(Part::board_power, pack({3, 4}));
  TurnTrace::set(Part::board_ldo, pack({0, 1, 2}));
  TurnTrace::set(Part::board_pins, pack({11, 10, 6, 5}));
  TurnTrace::set(Part::board_modes, pack({9, 7, 8}));
  if (read(0x03, 1) == 0x4a) {
    TurnTrace::set(Part::power_status, read(0x00, 1) << 8 | read(0x01, 1));
    TurnTrace::set(Part::battery_mv, read(0x34, 2));
    TurnTrace::set(Part::usb_mv, read(0x38, 2));
    TurnTrace::set(Part::system_mv, read(0x3a, 2));
    TurnTrace::set(Part::battery_percent, read(0xa4, 1));
  }
  (void)i2c_master_bus_rm_device(chip);
}

void take_link(Part sent, Part got, Part mean) {
  const auto answers = echo_got.exchange(0);
  const auto total = echo_ms.exchange(0);
  TurnTrace::set(sent, echo_sent.exchange(0));
  TurnTrace::set(got, answers);
  TurnTrace::set(mean, answers ? total / answers : 0);
}
} // namespace

void start_link_probe() {
  if (probe) {
    if (paused.exchange(false)) (void)esp_ping_start(probe);
    return;
  }
  esp_netif_ip_info_t address{};
  const auto station = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (!station || esp_netif_get_ip_info(station, &address) != ESP_OK || address.gw.addr == 0) return;
  esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
  config.count = ESP_PING_COUNT_INFINITE;
  config.interval_ms = 500;
  config.timeout_ms = 900;
  config.target_addr.type = IPADDR_TYPE_V4;
  config.target_addr.u_addr.ip4.addr = address.gw.addr;
  esp_ping_callbacks_t callbacks{};
  callbacks.on_ping_success = on_echo;
  callbacks.on_ping_timeout = on_lost;
  if (esp_ping_new_session(&config, &callbacks, &probe) != ESP_OK) {
    probe = nullptr;
    return;
  }
  (void)esp_ping_start(probe);
}

void pause_link_probe() {
  if (probe && !paused.exchange(true)) (void)esp_ping_stop(probe);
  note_power();
}

void note_link_after_turn() { take_link(Part::busy_sent, Part::busy_got, Part::busy_ms); }

uint32_t elapsed_ms_since(int64_t start_us) {
  return static_cast<uint32_t>(
      std::clamp<int64_t>((esp_timer_get_time() - start_us) / 1000, 0, UINT32_MAX));
}

// 802.11b alone carried 100 kB in under 1.5 s at -77 dBm on the robot. With the
// other rates allowed, the same place could barely open a connection.
bool link_is_weak() {
  uint8_t protocols = 0;
  const bool only_b = esp_wifi_get_protocol(WIFI_IF_STA, &protocols) == ESP_OK &&
                      protocols == WIFI_PROTOCOL_11B;
  const uint32_t limit = only_b ? 82 : 70; // -dBm
  return TurnTrace::read()[static_cast<std::size_t>(Part::signal)] >= limit;
}

void prepare_connection(const char* host) {
  for (const auto part : {Part::tls, Part::mbedtls, Part::cert, Part::sock, Part::connect_ms,
                          Part::connected, Part::attempts, Part::sent}) TurnTrace::set(part, 0);
  if (TurnTrace::read()[static_cast<std::size_t>(Part::stage)] == 1)
    take_link(Part::idle_sent, Part::idle_got, Part::idle_ms);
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
