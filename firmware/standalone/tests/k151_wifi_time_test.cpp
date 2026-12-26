#include "k151_wifi_time.hpp"

#include <array>
#include <cassert>
#include <cstring>
#include <deque>
#include <functional>
#include <string>
#include <vector>

using namespace stackchan::standalone;

struct MockQueue {
  size_t capacity;
  size_t item_size;
  std::deque<std::vector<uint8_t>> data;
};

namespace {
struct Handler { esp_event_base_t base; int32_t id; EventHandler handle; void* context; };
std::array<Handler, 5> handlers{};
std::function<void()> before_receive;
int64_t now_us = 1000;

void emit(esp_event_base_t base, int32_t id, void* data = nullptr) {
  const auto& entry = handlers.at(id);
  assert(entry.base == base && entry.id == id && entry.handle);
  entry.handle(entry.context, base, id, data);
}

void emit_clock_sync(int later_s = 0) {
  esp_netif_sntp_time_sync_t sample{};
  sample.tv.tv_sec = std::time(nullptr) + later_s;
  emit(NETIF_SNTP_EVENT, NETIF_SNTP_TIME_SYNC, &sample);
}
}

QueueHandle_t xQueueCreate(size_t capacity, size_t item_size) {
  return new MockQueue{capacity, item_size, {}};
}
int xQueueSend(QueueHandle_t queue, const void* event, int) {
  if (queue->data.size() == queue->capacity) return 0;
  const auto* bytes = static_cast<const uint8_t*>(event);
  queue->data.emplace_back(bytes, bytes + queue->item_size);
  return pdTRUE;
}
int xQueueReceive(QueueHandle_t queue, void* event, int) {
  if (before_receive) before_receive();
  if (queue->data.empty()) return 0;
  std::memcpy(event, queue->data.front().data(), queue->item_size);
  queue->data.pop_front();
  return pdTRUE;
}
void vQueueDelete(QueueHandle_t queue) { delete queue; }
int64_t esp_timer_get_time() { return now_us; }

esp_err_t esp_event_handler_instance_register(esp_event_base_t base, int32_t id, EventHandler handler,
                                             void* context, esp_event_handler_instance_t* instance) {
  auto& entry = handlers.at(id);
  assert(!entry.handle);
  entry = {base, id, handler, context};
  *instance = &entry;
  return ESP_OK;
}
esp_err_t esp_event_handler_instance_unregister(esp_event_base_t base, int32_t id,
                                               esp_event_handler_instance_t instance) {
  auto& entry = handlers.at(id);
  assert(&entry == instance && entry.base == base && entry.id == id);
  entry = {};
  return ESP_OK;
}

static std::vector<std::string> time_calls;
void esp_sntp_stop() { time_calls.push_back("stop"); }
void esp_sntp_init() { time_calls.push_back("start"); }
void esp_sntp_setservername(uint8_t index, const char* name) {
  assert(index == 0);
  time_calls.push_back(name);
}

static void lost_time_replies() {
  const std::atomic_bool stop{false};
  const std::array<uint8_t, 3> ssid{'l', 'a', 'b'};
  K151WifiTimePort port;
  assert(port.start(true, true, ssid, "lab-passphrase", "fixture-only-token", stop));
  assert(wifi_sleep_mode == WIFI_PS_NONE && applied_wifi.sta.scan_method == WIFI_ALL_CHANNEL_SCAN);
  emit(WIFI_EVENT, WIFI_EVENT_STA_START);
  assert(port.poll(stop));
  now_us += 20'000'000; // No time request before an address exists.
  assert(port.poll(stop) && time_calls.empty());
  emit(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED);
  emit(IP_EVENT, IP_EVENT_STA_GOT_IP);
  assert(port.poll(stop) && time_calls.empty());
  now_us += 3'999'000;
  assert(port.poll(stop) && time_calls.empty());
  using Calls = std::vector<std::string>;
  for (const char* server : {"time.google.com", "time.cloudflare.com", "pool.ntp.org"}) {
    time_calls.clear();
    now_us += 4'000'000;
    assert(port.poll(stop) && time_calls == Calls({"stop", server, "start"}));
    assert(port.poll(stop) && time_calls.size() == 3 && !port.live_network_ready());
  }
  time_calls.clear();
  emit_clock_sync();
  assert(port.poll(stop) && port.live_network_ready());
  now_us += 60'000'000;
  assert(port.poll(stop) && time_calls.empty()); // The hourly client keeps itself fresh.
}

// 802.11b alone first; a router that refuses it is met with every rate.
static void refused_connections() {
  const std::atomic_bool stop{false};
  const std::array<uint8_t, 3> ssid{'l', 'a', 'b'};
  K151WifiTimePort port;
  assert(port.start(true, true, ssid, "lab-passphrase", "fixture-only-token", stop));
  emit(WIFI_EVENT, WIFI_EVENT_STA_START);
  for (const int expected : {1, 1, 7, 7, 1}) {
    wifi_protocols = 0;
    assert(port.poll(stop) && wifi_protocols == expected);
    emit(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED);
    assert(port.poll(stop));
    now_us += 60'000'000;
  }
}

// Let in by the router, but no address follows and the driver says nothing.
static void silent_connection() {
  const std::atomic_bool stop{false};
  const std::array<uint8_t, 3> ssid{'l', 'a', 'b'};
  K151WifiTimePort port;
  assert(port.start(true, true, ssid, "lab-passphrase", "fixture-only-token", stop));
  emit(WIFI_EVENT, WIFI_EVENT_STA_START);
  assert(port.poll(stop));
  emit(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED);
  now_us += 30'000'000;
  assert(port.poll(stop) && wifi_disconnects == 0);
  now_us += 1'000'000;
  assert(port.poll(stop) && wifi_disconnects == 1);
  emit(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED); // The driver's own report of it.
  wifi_protocols = 0;
  assert(port.poll(stop) && wifi_disconnects == 1 && wifi_protocols == 0);
  now_us += 1'000'000;
  assert(port.poll(stop) && wifi_protocols != 0); // A new attempt.
  emit(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED);
  emit(IP_EVENT, IP_EVENT_STA_GOT_IP);
  assert(port.poll(stop));
  emit_clock_sync();
  assert(port.poll(stop) && port.live_network_ready() && wifi_disconnects == 1);
}

// The ten-minute time reply arrives while an answer keeps the owner busy.
static void late_time_reply() {
  const std::atomic_bool stop{false};
  const std::array<uint8_t, 3> ssid{'l', 'a', 'b'};
  K151WifiTimePort port;
  assert(port.start(true, true, ssid, "lab-passphrase", "fixture-only-token", stop));
  emit(WIFI_EVENT, WIFI_EVENT_STA_START);
  assert(port.poll(stop));
  emit(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED);
  emit(IP_EVENT, IP_EVENT_STA_GOT_IP);
  emit_clock_sync();
  assert(port.poll(stop) && port.live_network_ready());
  now_us += 600'000'000;
  emit_clock_sync(600);
  now_us += 28'000'000;
  assert(port.poll(stop) && port.admission_flag().load());
  now_us += 600'000'000;
  emit_clock_sync(1228 + 20); // Really another time.
  assert(!port.poll(stop));
}

int main() {
  lost_time_replies();
  late_time_reply();
  silent_connection();
  refused_connections();
  const std::atomic_bool stop{false};
  const std::array<uint8_t, 3> ssid{'l', 'a', 'b'};

  for (const auto route_event : {WIFI_EVENT_STA_DISCONNECTED, IP_EVENT_STA_GOT_IP}) {
    K151WifiTimePort port;
    assert(port.start(true, true, ssid, "lab-passphrase", "fixture-only-token", stop));
    emit(WIFI_EVENT, WIFI_EVENT_STA_START);
    assert(port.poll(stop));
    emit(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED);
    emit(IP_EVENT, IP_EVENT_STA_GOT_IP);
    assert(port.poll(stop));
    emit_clock_sync();
    assert(port.poll(stop) && port.allow_paid_request(true, false));

    emit_clock_sync(); // Queued on the old route, then delayed until after route revocation.
    emit(route_event == WIFI_EVENT_STA_DISCONNECTED ? WIFI_EVENT : IP_EVENT, route_event);
    assert(!port.allow_paid_request(true, false));
    before_receive = [&] {
      assert(!port.admission_flag().load());
      assert(!port.allow_paid_request(true, false));
    };
    assert(port.poll(stop));
    before_receive = {};
    assert(!port.allow_paid_request(true, false));

    if (route_event == WIFI_EVENT_STA_DISCONNECTED) {
      emit_clock_sync(); // Disconnection with a queued SDK notification but no new IP.
      assert(port.poll(stop) && !port.allow_paid_request(true, false));
      now_us += 1'000'000;
      assert(port.poll(stop));
      emit(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED);
      emit(IP_EVENT, IP_EVENT_STA_GOT_IP);
      assert(port.poll(stop));
    }
    emit_clock_sync();
    assert(port.poll(stop) && port.allow_paid_request(true, false));
  }
}
