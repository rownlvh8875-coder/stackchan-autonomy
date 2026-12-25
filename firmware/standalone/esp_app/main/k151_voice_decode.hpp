// SPDX-License-Identifier: MIT
// Bounded JSON schema and raw-PCM decoding; dormant until device approval.
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "gpt_agent.hpp"
#include "live_wire.hpp"
namespace stackchan::standalone {
class K151VoiceDecoder final {
 public:
  static const char* compiled_link_marker();
  static bool transcription(std::span<const uint8_t> json, std::string& text);
  static bool response_text(std::span<const uint8_t> json, std::string& text);
  // Hosted web search items may precede the single final message.
  static bool agent_reply(std::span<const uint8_t> json, AgentReply& reply);
  static bool speech_pcm(std::span<const uint8_t> bytes, std::vector<int16_t>& pcm);
};

// Single Realtime synthesis response. The transport supplies whole UTF-8 text
// messages on the same task. PCM is released only after both terminal events.
class K151RealtimeSpeechExchange final {
 public:
  static constexpr std::size_t kMaxEventBytes = 32 * 1024;
  enum class State { connecting, ready, waiting_response, audio, audio_done, complete, failed };

  // Compact speech arrives as 8 kHz G.711 and is returned as 24 kHz PCM too.
  explicit K151RealtimeSpeechExchange(bool compact = false) : compact_(compact) {}
  ~K151RealtimeSpeechExchange();
  K151RealtimeSpeechExchange(const K151RealtimeSpeechExchange&) = delete;
  K151RealtimeSpeechExchange& operator=(const K151RealtimeSpeechExchange&) = delete;

  static std::optional<std::string> response_request(std::string_view voice,
                                                     std::string_view answer,
                                                     bool compact = false);
  bool begin_response();
  bool accept(std::span<const uint8_t> message);
  State state() const { return state_; }
  bool model_check() const { return model_check_; }
  std::vector<uint8_t> take_pcm();

 private:
  bool fail();
  const bool compact_;
  State state_ = State::connecting;
  bool conversation_created_ = false;
  bool session_pcm24k_ = false;
  bool model_check_ = false;
  std::string response_id_;
  std::string item_id_;
  std::vector<uint8_t> pcm_;
};

// Server messages of the speech-to-speech service.
class K151LiveDecoder final : public LiveDecoder {
 public:
  bool decode(std::span<const uint8_t> json, LiveMessage& out, std::vector<int16_t>& pcm24k) override;
};
}  // namespace stackchan::standalone
