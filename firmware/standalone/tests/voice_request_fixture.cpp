// SPDX-License-Identifier: MIT
// Print the exact speech-to-text and speech request text the robot sends, so
// the PC preflight and the firmware cannot drift apart.
#include "k151_voice_decode.hpp"
#include "openai_http_wire.hpp"
#include <iostream>
#include <string_view>
#include <vector>
using namespace stackchan::standalone;
int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const std::string_view kind(argv[1]);
  if (kind == "speech" || kind == "compact") {
    const auto body = K151RealtimeSpeechExchange::response_request("marin", "질문", kind == "compact");
    if (!body) return 1;
    std::cout << *body;
    return 0;
  }
  if (std::string_view(argv[1]) == "wav") { // PCM16 in, upload bytes out.
    std::vector<int16_t> pcm;
    for (int low; (low = std::cin.get()) != EOF;)
      pcm.push_back(static_cast<int16_t>(low | std::cin.get() << 8));
    const auto wav = speech_wav(pcm);
    if (wav.size() != speechwav::encoded_size(pcm.size())) return 3;
    std::cout.write(reinterpret_cast<const char*>(wav.data()), static_cast<std::streamsize>(wav.size()));
    return 0;
  }
  const auto plan = httpwire::transcription_body("gpt-transcribe", 2400);
  if (!plan) return 1;
  std::cout << "{\"prefix\":" << httpwire::json_quote(plan->prefix)
            << ",\"suffix\":" << httpwire::json_quote(plan->suffix) << "}";
}
