// SPDX-License-Identifier: MIT
// The paid voice cycle calls this adapter only while the local runtime owns it.
#include "k151_voice_api_adapter.hpp"
#include "turn_trace.hpp"

#include <ctime>
#include <esp_timer.h>
#include <utility>

namespace stackchan::standalone {
namespace {
struct StageTime {
  TurnTrace::Part part;
  int64_t started = esp_timer_get_time();
  ~StageTime() {
    TurnTrace::set(part, static_cast<uint32_t>((esp_timer_get_time() - started) / 1000));
  }
};
bool refused(uint32_t line = __builtin_LINE()) {
  return TurnTrace::refuse(TurnTrace::Part::request, line);
}
} // namespace

const char* K151HttpChannel::compiled_link_marker() {
  return "K151 fixed-host HTTPS stage adapter compiled; NOT STARTED";
}

bool K151HttpChannel::post_once(
    const VoiceApiRequest& req, const std::function<bool()>& spend_dispatch,
    std::vector<uint8_t>& body, uint64_t& completed_ms) {
  body.clear();
  completed_ms = 0;
  const auto live_network = [this]() {
    return owner_.load() && network_.live_network_ready() && owner_.load();
  };
  if (model_check_ || !spend_dispatch || !live_network() || !consent_.load() || stop_.load())
    return refused();
  const StageTime timed{req.stage == VoiceApiStage::transcribe ? TurnTrace::Part::stt_ms :
                        req.stage == VoiceApiStage::respond ? TurnTrace::Part::gpt_ms :
                                                              TurnTrace::Part::tts_ms};
  if (req.stage == VoiceApiStage::synthesize && realtime_speech_model(req.model)) {
    EphemeralApiKey key;
    const bool spoken = req.fixed_path == kRealtimeSpeechPath && network_.copy_api_key(key) &&
        realtime_.synthesize_once(req, key.view(), live_network, consent_, stop_,
                                  spend_dispatch, body, completed_ms, model_check_);
    if (!spoken) agent_.drop_unheard_turn();
    return spoken;
  }
  httpwire::Endpoint endpoint;
  switch (req.stage) {
    case VoiceApiStage::transcribe:
      endpoint = httpwire::Endpoint::transcription;
      break;
    case VoiceApiStage::respond:
      endpoint = httpwire::Endpoint::responses;
      break;
    case VoiceApiStage::synthesize:
      endpoint = httpwire::Endpoint::speech;
      break;
    default:
      return refused();
  }
  if (req.fixed_path != httpwire::path(endpoint)) return refused();
  std::string prepared;
  if (req.stage == VoiceApiStage::respond && agent_.attached()) {
    // One paid request: hosted search runs inside it, so the stage permit and
    // the durable per-turn budget keep their existing meaning.
    const auto now_us = esp_timer_get_time();
    const auto wall = std::time(nullptr);
    if (now_us < 0 || wall < 0) return refused();
    auto json = agent_.request_body(req.model, req.text, static_cast<uint64_t>(now_us / 1000),
                                    static_cast<uint64_t>(wall));
    if (!json) return refused();
    prepared = std::move(*json);
  }
  struct WipePrepared {
    std::string& text;
    ~WipePrepared() { agent::wipe(text); }
  } wipe_prepared{prepared};
  EphemeralApiKey one_request_key;
  if (!network_.copy_api_key(one_request_key)) return refused();
  K151HttpsVoicePort::Request posted{endpoint, req.model, req.voice,
                                    req.text, req.pcm24k, prepared};
  K151HttpsVoicePort::Reply result{};
  // post_once() consumes spend_dispatch() exactly once before establishing
  // TLS. The durable budget was ALREADY spent by OfflineVoiceCycle::stage;
  // this callback consumes only the separate in-RAM session-epoch ticket.
  const bool sent = http_.post_once(posted, one_request_key.view(), live_network,
                                    consent_, stop_, spend_dispatch, result);
  one_request_key.clear();
  if (stop_.load() || !consent_.load() || !live_network()) return refused();
  model_check_ = model_access_denied(result.status);
  if (!sent || model_check_) return refused();
  completed_ms = result.received_ms;
  body = std::move(result.body);
  return !body.empty();
}

bool K151ReplyCodec::response_text(std::span<const uint8_t> bytes, std::string& out) {
  if (!agent_.attached()) return K151VoiceDecoder::response_text(bytes, out);
  AgentReply reply;
  const auto now_us = esp_timer_get_time();
  if (now_us < 0 || !K151VoiceDecoder::agent_reply(bytes, reply)) return false;
  auto speech = agent_.accept(reply, static_cast<uint64_t>(now_us / 1000));
  agent::wipe(reply.speech);
  agent::wipe(reply.note);
  if (!speech) return false;
  out = std::move(*speech);
  return true;
}

K151VoiceApiAdapter::K151VoiceApiAdapter(
    const K151WifiTimePort& network,
    const std::atomic_bool& consent, const std::atomic_bool& local_owner,
    const std::atomic_bool& stop)
    : http_(network, consent, local_owner, stop, agent_), codec_(agent_),
      binding_(http_, codec_, []() {
        return static_cast<uint64_t>(esp_timer_get_time() / 1000);
      }, stop, consent, network.admission_flag()) {}

const char* K151VoiceApiAdapter::compiled_link_marker() {
  return K151HttpChannel::compiled_link_marker();
}

} // namespace stackchan::standalone
