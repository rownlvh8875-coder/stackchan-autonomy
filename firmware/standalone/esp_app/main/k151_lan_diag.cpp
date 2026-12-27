// SPDX-License-Identifier: MIT
#include "k151_lan_diag.hpp"
#include "k151_lan_voice.hpp"
#ifdef STACKCHAN_K151_LAN_DIAG
#include "k151_camera.hpp"
#include "k151_live_task.hpp"
#include "lan_diag.hpp"
#include "live_health.hpp"
#include "over_trace.hpp"
#include "robot_name.hpp"
#include "turn_trace.hpp"
#include <esp_app_desc.h>
#include <esp_heap_caps.h>
#include <esp_netif.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lwip/sockets.h>
#include <psa/crypto.h>
#include <cstdio>
#include <ctime>
#include <unistd.h>

extern const uint8_t device_keys[] asm("_binary_jarvis_lan_start");

namespace stackchan::standalone::lan {
namespace {
// No reference to the voice engine, NVS or credentials in the network worker.
K151LiveTask worker;
const std::atomic_bool *admission = nullptr, *stopped = nullptr;
std::atomic_bool enabled{false};
std::atomic<unsigned> shown{0};
portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
LiveLog copy;
unsigned completed = 0;
psa_key_id_t rx = 0, tx = 0;
int sock = -1;
uint32_t boot = 0;
Gate gate;

bool allowed() {
  return enabled.load() && admission->load() && !stopped->load();
}

bool load_key(const uint8_t* bytes, psa_key_usage_t use, psa_key_id_t& key) {
  psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
  psa_set_key_usage_flags(&a, use);
  psa_set_key_algorithm(&a, PSA_ALG_GCM);
  psa_set_key_type(&a, PSA_KEY_TYPE_AES);
  psa_set_key_bits(&a, 256);
  auto result = psa_import_key(&a, bytes, 32, &key);
  psa_reset_key_attributes(&a);
  return result == PSA_SUCCESS;
}

esp_netif_ip_info_t address() {
  esp_netif_ip_info_t info{};
  auto* net = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (!net || !esp_netif_is_netif_up(net) || esp_netif_get_ip_info(net, &info) != ESP_OK) return {};
  return info;
}

// Keep the published log and its counter together. Only the owner ever touches live_log.
size_t describe(std::span<char> text) {
  LiveLog log;
  unsigned turns;
  portENTER_CRITICAL(&guard);
  log = copy;
  turns = completed;
  portEXIT_CRITICAL(&guard);
  int signal = 0;
  if (esp_wifi_sta_get_rssi(&signal) != ESP_OK || signal < -127 || signal > 0) signal = 0;
  using P = OverTrace::Part;
  int n = std::snprintf(text.data(), text.size(),
      "J1 %.12s %u %llu %u %d %u %u %u %u %u %u %u %u %u %u %u %u %u",
      esp_app_get_description()->version, unsigned(boot),
      static_cast<unsigned long long>(esp_timer_get_time() / 1000), shown.load(), signal,
      unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
      unsigned(NameScores::heard.load()), unsigned(NameScores::near.load()), turns,
      unsigned(OverTrace::get(P::answer)), unsigned(OverTrace::get(P::fired)),
      unsigned(OverTrace::get(P::most)), unsigned(OverTrace::get(P::enough)),
      unsigned(LookTrace::attempts.load()), unsigned(LookTrace::step.load()),
      unsigned(LookTrace::bright.load()), unsigned(LookTrace::spread.load()),
      unsigned(LookTrace::bytes.load()));
  if (n <= 0 || size_t(n) >= text.size()) return 0;
  if (OverTrace::lead_ready.load()) {
    const int added = std::snprintf(text.data() + n, text.size() - n, " %u %u",
        unsigned(OverTrace::lead_count.load()), unsigned(OverTrace::lead_ms.load()));
    if (added <= 0 || size_t(added) >= text.size() - n) return 0;
    text[1] = '2';
    n += added;
  }
  size_t len = log.format(text.subspan(n));
  return len ? size_t(n) + len : 0;
}

bool service(void*) {
  if (!allowed()) {
    vTaskDelay(pdMS_TO_TICKS(200));
    return false;
  }
#ifdef STACKCHAN_K151_LAN_VOICE
  const auto local_info = address();
  if (!voice::diagnostic_ready(sock,ntohl(local_info.ip.addr),ntohl(local_info.netmask.addr),
                               shown.load()==unsigned(K151VoiceStatus::listening)+1)) return false;
#endif
  sockaddr_in from{};
  socklen_t len = sizeof(from);
  std::array<uint8_t, request_size + 1> packet{};
  const auto n = recvfrom(sock, packet.data(), packet.size(), 0, reinterpret_cast<sockaddr*>(&from), &len);
  if (n != int(request_size) || from.sin_family != AF_INET ||
      !std::equal(query.begin(), query.end(), packet.begin()) || !allowed()) return false;
  uint32_t source = ntohl(from.sin_addr.s_addr);
  auto info = address();
  if (!neighbor(source, ntohl(info.ip.addr), ntohl(info.netmask.addr))) return false;
  std::array<uint8_t, body + tag_size> plain{};
  size_t used = 0;
  if (psa_aead_decrypt(rx, PSA_ALG_GCM, packet.data()+4, nonce_size, packet.data(), 4,
                       packet.data()+header, body+tag_size, plain.data(), plain.size(), &used) != PSA_SUCCESS ||
      used != body || !gate.accept(std::span(plain).first<body>(), std::span(packet).subspan<4,nonce_size>(),
                                   source, ntohs(from.sin_port), std::time(nullptr), esp_timer_get_time()/1000))
    return false;
  std::array<char, max_text> message{};
  auto amount = describe(message);
  std::array<uint8_t, header + max_text + tag_size> response{};
  std::copy(reply.begin(), reply.end(), response.begin());
  if (!amount || psa_generate_random(response.data()+4, nonce_size) != PSA_SUCCESS ||
      psa_aead_encrypt(tx, PSA_ALG_GCM, response.data()+4, nonce_size, packet.data(), request_size,
                       reinterpret_cast<const uint8_t*>(message.data()), amount, response.data()+header,
                       response.size()-header, &used) != PSA_SUCCESS || !allowed()) return false;
  (void)sendto(sock, response.data(), header + used, 0, reinterpret_cast<sockaddr*>(&from), len);
  return false;
}
} // namespace

uint32_t station_ip() { return allowed() ? ntohl(address().ip.addr) : 0; }

void snapshot() {
  portENTER_CRITICAL(&guard);
  copy = live_log;
  completed = TurnTrace::turn();
  portEXIT_CRITICAL(&guard);
}

void status(K151VoiceStatus value) { shown.store(unsigned(value) + 1); }

void stop() {
  enabled.store(false);
  if (!worker.stop()) return;
#ifdef STACKCHAN_K151_LAN_VOICE
  voice::stop();
#endif
  if (sock >= 0) { close(sock); sock = -1; }
  if (rx) { (void)psa_destroy_key(rx); rx = 0; }
  if (tx) { (void)psa_destroy_key(tx); tx = 0; }
}

// Optional, private, installed Gemini image only. Failure never starts or stops audio.
void start(const std::atomic_bool& admitted, const std::atomic_bool& stop_flag) {
  if (sock >= 0 || !admitted.load() || stop_flag.load()) return;
  admission = &admitted;
  stopped = &stop_flag;
  if (std::equal(device_keys, device_keys + 32, device_keys + 32) ||
      psa_crypto_init() != PSA_SUCCESS ||
      !load_key(device_keys, PSA_KEY_USAGE_DECRYPT, rx) ||
      !load_key(device_keys + 32, PSA_KEY_USAGE_ENCRYPT, tx) ||
      psa_generate_random(reinterpret_cast<uint8_t*>(&boot), sizeof(boot)) != PSA_SUCCESS) {
    stop();
    return;
  }
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  const timeval timeout{0, 200000};
  sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (sock < 0 || setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
      setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0 ||
      bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    stop();
    return;
  }
#ifdef STACKCHAN_K151_LAN_VOICE
  voice::start();
#endif
  snapshot();
  enabled.store(true);
  if (!worker.start(service, nullptr)) stop();
}
} // namespace stackchan::standalone::lan
#endif
