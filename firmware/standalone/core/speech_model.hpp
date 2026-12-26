// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <string_view>

namespace stackchan::standalone {

// Stored choices are stable wire IDs. Zero represents the legacy absence of a
// choice. An unknown byte must never be mapped to an allowed model.
enum class SpeechModel : uint8_t { none = 0, realtime_mini = 1, gemini_live = 2 };

inline constexpr std::string_view speech_model_name(SpeechModel model) {
  switch (model) {
    case SpeechModel::realtime_mini: return "gpt-realtime-2.1-mini";
    case SpeechModel::gemini_live: return "gemini-4-live"; // The whole conversation, not only speech.
    default: return {};
  }
}

inline constexpr bool realtime_speech_model(std::string_view model) {
  return model == speech_model_name(SpeechModel::realtime_mini);
}

inline constexpr bool live_speech_model(std::string_view model) {
  return model == speech_model_name(SpeechModel::gemini_live);
}

inline constexpr bool model_access_denied(int status) {
  return status == 401 || status == 403 || status == 404;
}

} // namespace stackchan::standalone
