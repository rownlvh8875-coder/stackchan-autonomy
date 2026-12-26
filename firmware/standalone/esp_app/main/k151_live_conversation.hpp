// SPDX-License-Identifier: MIT
// The speech-to-speech service wired to the robot. Exists only when the owner's
// settings choose it; otherwise the three-step path stays as it is.
#pragma once

#include "gpt_agent.hpp"
#include "k151_live_link.hpp"
#include "k151_live_task.hpp"
#include "k151_voice_decode.hpp"
#include "live_voice.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace stackchan::standalone {

class K151LiveConversation final {
 public:
  K151LiveConversation(Session& session, PersistentGuard& ledger, GptAgent& agent, VoiceSpeakerPort& speaker,
                       const K151WifiTimePort& network, const std::atomic_bool& owner,
                       const std::atomic_bool& consent, const std::atomic_bool& stop,
                       const std::atomic_bool& trusted_time, std::function<void()> face_changed,
                       std::function<std::vector<uint8_t>()> look, std::function<void(float)> voice_level, std::function<bool()> talked_over);
  ~K151LiveConversation();
  bool start(std::string model);
  // Connect as soon as the robot listens, while the owner is still speaking.
  void question_opened(uint64_t now_ms, uint64_t unix_seconds);
  // Between conversations nothing stays connected.
  void rest() { if (talk_.usable()) talk_.close(); }
  bool connected() const { return talk_.phase() != LiveTalk::Phase::closed; }
  bool model_check() const { return link_.model_check(); }
  LiveVoice& voice() { return voice_; }
#ifdef STACKCHAN_K151_LAN_VOICE
  // Called only by the owner with the wake microphone paused and the previous
  // WebSocket closed. No memory or tool handlers participate in this turn.
  bool wireless_idle() const { return !talk_.usable() && !connected(); }
  std::string_view wireless_model() const { return model_; }
  LiveTalk& wireless_talk() { isolated_.store(true); return talk_; }
#endif
  // False if the network task did not end. This object must then stay alive.
  bool shutdown();
  void record_result() {
    if (auto result = voice_.take_result()) {
      result->signal = signal_;
      quality_.observe(*result);
      live_log.append(*result);
    }
  }

 private:
#ifdef STACKCHAN_K151_LAN_VOICE
  std::atomic_bool isolated_{false};
#endif
  GptAgent& agent_;
  K151LiveLink link_;
  K151LiveDecoder decoder_;
  LiveTalk talk_;
  LiveVoice voice_;
  K151LiveTask task_;
  LiveQuality quality_;
  uint8_t signal_ = 0;
  std::string model_;
};

} // namespace stackchan::standalone
