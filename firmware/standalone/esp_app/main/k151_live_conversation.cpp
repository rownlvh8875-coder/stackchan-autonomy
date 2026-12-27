// SPDX-License-Identifier: MIT
#include "k151_live_conversation.hpp"

#include <ctime>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sdkconfig.h>
#include <utility>

#ifndef CONFIG_LWIP_TCP_TMR_INTERVAL
#error "This ESP-IDF has no setting for the resend timer"
#elif CONFIG_LWIP_TCP_TMR_INTERVAL != 100 || CONFIG_LWIP_TCP_OOSEQ_MAX_PBUFS != 12
#error "sdkconfig.defaults was not applied: delete the old sdkconfig"
#endif

namespace stackchan::standalone {
namespace {
constexpr std::string_view kVoice = "Puck";
}

K151LiveConversation::K151LiveConversation(
    Session& session, PersistentGuard& ledger, GptAgent& agent, VoiceSpeakerPort& speaker,
    const K151WifiTimePort& network, const std::atomic_bool& owner, const std::atomic_bool& consent,
    const std::atomic_bool& stop, const std::atomic_bool& trusted_time, std::function<void()> face_changed,
    std::function<std::vector<uint8_t>()> look, std::function<void(float)> voice_level,
    std::function<bool()> talked_over)
    : agent_(agent), link_(network, consent, owner, stop),
      talk_(link_, decoder_, [this](const LiveCall& call) -> std::optional<std::string> {
#ifdef STACKCHAN_K151_LAN_VOICE
        if (isolated_.load()) return std::nullopt;
#endif
        return link_.look_up(call);
      }),
      voice_(session, ledger, talk_, agent, speaker, stop, consent, trusted_time,
             {[] { return static_cast<uint64_t>(esp_timer_get_time() / 1000); },
              [] { vTaskDelay(pdMS_TO_TICKS(5)); },
              [&network] { return !network.live_network_ready(); },
              [this](uint64_t now_ms) { question_opened(now_ms, static_cast<uint64_t>(std::time(nullptr))); },
              std::move(face_changed), std::move(look),
              [] { return static_cast<uint64_t>(std::time(nullptr)); }, std::move(voice_level),
              std::move(talked_over)}) {}

K151LiveConversation::~K151LiveConversation() { (void)shutdown(); }

bool K151LiveConversation::start(std::string model) {
  model_ = std::move(model);
  return talk_.prepare() &&
         task_.start([](void* self) {
           auto& service = *static_cast<K151LiveConversation*>(self);
           service.link_.expire_ticket();
           return service.talk_.work();
         }, this);
}

void K151LiveConversation::question_opened(uint64_t now_ms, uint64_t unix_seconds) {
  int dbm = 0;
  signal_ = 0;
  if (esp_wifi_sta_get_rssi(&dbm) == ESP_OK && dbm < 0 && dbm >= -127) {
    signal_ = static_cast<uint8_t>(-dbm);
    quality_.signal(dbm);
  }
  if (talk_.usable()) return;
#ifdef STACKCHAN_K151_LAN_VOICE
  isolated_.store(false);
#endif
  talk_.prefer_small(quality_.small());
  if (auto setup = agent_.live_setup(model_, kVoice, now_ms, unix_seconds, quality_.brief()))
    talk_.open(std::move(*setup));
}

bool K151LiveConversation::shutdown() {
  talk_.close();
  if (!task_.stop()) return false;
  while (talk_.phase() != LiveTalk::Phase::closed) (void)talk_.work();
  return true;
}

} // namespace stackchan::standalone
