// SPDX-License-Identifier: MIT
// Compile-only ESP32-S3 binding. The HOLD entrypoint does not construct this.
#pragma once
#include "voice_api_bridge.hpp"
#include "k151_https_voice.hpp"
#include "k151_realtime_speech.hpp"
#include "k151_wifi_time.hpp"
#include "k151_voice_decode.hpp"
#include <atomic>
#include <cstdint>
#include <string_view>

namespace stackchan::standalone {

// TLS client uses a fresh zeroized per-request API key snapshot from
// K151WifiTimePort. It never holds an unowned string_view between requests.
class K151HttpChannel final : public VoiceHttpChannel {
 public:
  K151HttpChannel(const K151WifiTimePort& network,
                  const std::atomic_bool& owner_consent,
                  const std::atomic_bool& local_owner,
                  const std::atomic_bool& physical_stop, GptAgent& agent)
      : network_(network), consent_(owner_consent), owner_(local_owner), stop_(physical_stop),
        agent_(agent) {}
  static const char* compiled_link_marker();
  bool post_once(const VoiceApiRequest& request,
                 const std::function<bool()>& spend_dispatch,
                 std::vector<uint8_t>& body,
                 uint64_t& completed_ms) override;
  bool model_check() const { return model_check_; }
 private:
  const K151WifiTimePort& network_;
  const std::atomic_bool& consent_;
  const std::atomic_bool& owner_;
  const std::atomic_bool& stop_;
  GptAgent& agent_;
  K151HttpsVoicePort http_;
  K151RealtimeSpeechPort realtime_;
  bool model_check_ = false;
};

class K151ReplyCodec final : public VoiceReplyCodec {
 public:
  explicit K151ReplyCodec(GptAgent& agent) : agent_(agent) {}
  bool transcription(std::span<const uint8_t> bytes, std::string& out) override {
    return K151VoiceDecoder::transcription(bytes, out);
  }
  bool response_text(std::span<const uint8_t> bytes, std::string& out) override;
  bool speech_pcm(std::span<const uint8_t> bytes,
                  std::vector<int16_t>& out) override {
    return K151VoiceDecoder::speech_pcm(bytes, out);
  }
 private:
  GptAgent& agent_;
};

// The local runtime owns a single session-scoped instance.
class K151VoiceApiAdapter final {
 public:
  K151VoiceApiAdapter(const K151WifiTimePort& network,
                      const std::atomic_bool& consent,
                      const std::atomic_bool& local_owner,
                      const std::atomic_bool& stop);
  static const char* compiled_link_marker();
  VoiceApiPort& api() { return binding_; }
  bool model_check() const { return http_.model_check(); }
  // Continuous owner loop only. Notes use the caller's guarded NVS port.
  void enable_agent(AtomicKv& notes) { agent_.attach(notes); }
  void end_agent_session() { agent_.end_session(); }
  GptAgent& agent() { return agent_; }
  RobotFace face() const { return agent_.face(); }
 private:
  GptAgent agent_;
  K151HttpChannel http_;
  K151ReplyCodec codec_;
  BoundVoiceApiPort binding_;
};
} // namespace stackchan::standalone
