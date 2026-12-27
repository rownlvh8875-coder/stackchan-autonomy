// SPDX-License-Identifier: MIT
// Gemini Live messages (BidiGenerateContent). Text building only: no sockets,
// no JSON parser and no device I/O.
#pragma once

#include "openai_http_wire.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace stackchan::standalone {

// One function call from the model. Every field is untrusted input.
struct LiveCall {
  std::string id, name;
  std::string text;  // "text" or "place".
  double number = 0; // "number", "seconds", "level", or "on" as 0 or 1.
  double latitude = 0, longitude = 0;
};

// What one server message said. Sound is appended to the caller's buffer.
struct LiveMessage {
  bool setup_complete = false;
  bool turn_complete = false;
  bool going_away = false;
  bool voice = false; // The service has noticed somebody speaking.
  std::string heard, said;
  std::vector<LiveCall> calls;
  std::vector<std::string> cancelled;
};

class LiveDecoder {
 public:
  virtual ~LiveDecoder() = default;
  // False for a message that is damaged or reports an error. Unknown fields are
  // skipped: the service adds new ones.
  virtual bool decode(std::span<const uint8_t> json, LiveMessage& out, std::vector<int16_t>& pcm24k) = 0;
};

namespace livewire {
inline constexpr char kDayUnits[] =
    "기간을 말할 때 하루는 1일, 이틀은 2일, 사흘(사흘은, 사흘 동안)은 3일, 나흘은 4일, 닷새는 5일이다. "
    "발음이 비슷한 '사흘'과 '사 일'을 구별한다.\n";
inline constexpr std::string_view kActivityStart = R"({"realtimeInput":{"activityStart":{}}})";
inline constexpr std::string_view kActivityEnd = R"({"realtimeInput":{"activityEnd":{}}})";
inline constexpr std::size_t kMaxSetupBytes = 24 * 1024;

inline void append_base64(std::string& out, std::span<const uint8_t> bytes) {
  constexpr char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  for (std::size_t i = 0; i < bytes.size(); i += 3) {
    const std::size_t left = bytes.size() - i;
    const uint32_t three = static_cast<uint32_t>(bytes[i]) << 16U |
                           (left > 1 ? static_cast<uint32_t>(bytes[i + 1]) << 8U : 0U) |
                           (left > 2 ? bytes[i + 2] : 0U);
    out.push_back(digits[three >> 18U]);
    out.push_back(digits[three >> 12U & 63U]);
    out.push_back(left > 1 ? digits[three >> 6U & 63U] : '=');
    out.push_back(left > 2 ? digits[three & 63U] : '=');
  }
}

// 16 kHz mono PCM16, little endian like the robot itself.
inline void audio_message(std::string& out, std::span<const int16_t> pcm, bool half_rate = false) {
  out.assign(half_rate ? R"({"realtimeInput":{"audio":{"mimeType":"audio/pcm;rate=8000","data":")"
                       : R"({"realtimeInput":{"audio":{"mimeType":"audio/pcm;rate=16000","data":")");
  append_base64(out, {reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(int16_t)});
  out += R"("}}})";
}

// With a picture, the model sees it before it goes on speaking.
inline std::string tool_response(std::string_view id, std::string_view name, std::string_view result,
                                 std::span<const uint8_t> jpeg = {}) {
  using httpwire::json_quote;
  std::string body = R"({"toolResponse":{"functionResponses":[{"id":)" + json_quote(id) + R"(,"name":)" +
                     json_quote(name) + R"(,"response":{"result":)" + json_quote(result) + "}";
  if (!jpeg.empty()) {
    body.reserve(body.size() + jpeg.size() / 3 * 4 + 100);
    body += R"(,"parts":[{"inlineData":{"mimeType":"image/jpeg","data":")";
    append_base64(body, jpeg);
    body += "\"}}]";
  }
  return body + "}]}}";
}
// Words for the model that nobody spoke. It answers at once.
inline std::string text_turn(std::string_view text) {
  return R"({"clientContent":{"turns":[{"role":"user","parts":[{"text":)" + httpwire::json_quote(text) +
         R"(}]}],"turnComplete":true}})";
}

inline std::string setup(std::string_view model, std::string_view voice, std::string_view instructions,
                         std::string_view function_declarations) {
  using httpwire::json_quote;
  if (!httpwire::identifier(model) || !httpwire::identifier(voice)) return {};
  std::string body = R"({"setup":{"model":)" + json_quote("models/" + std::string(model)) +
      R"(,"generationConfig":{"responseModalities":["AUDIO"],"speechConfig":{"voiceConfig":)"
      R"({"prebuiltVoiceConfig":{"voiceName":)" + json_quote(voice) +
      R"(}}}},"systemInstruction":{"parts":[{"text":)" + json_quote(instructions) +
      R"(}]},"inputAudioTranscription":{},"outputAudioTranscription":{},)"
      // The robot decides itself when a question starts and ends.
      R"("realtimeInputConfig":{"automaticActivityDetection":{"disabled":true}})";
  if (!function_declarations.empty())
    body += R"(,"tools":[{"functionDeclarations":)" + std::string(function_declarations) + "}]";
  body += "}}";
  return body.size() <= kMaxSetupBytes ? body : std::string{};
}
} // namespace livewire
} // namespace stackchan::standalone
