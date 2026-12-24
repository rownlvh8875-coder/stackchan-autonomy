// SPDX-License-Identifier: MIT
// Print the exact speech-to-text and speech request text the robot sends, so
// the PC preflight and the firmware cannot drift apart.
#include "k151_voice_decode.hpp"
#include "openai_http_wire.hpp"
#include <iostream>
#include <string_view>
using namespace stackchan::standalone;
int main(int argc, char** argv) {
  if (argc != 2) return 2;
  if (std::string_view(argv[1]) == "speech") {
    const auto body = K151RealtimeSpeechExchange::response_request("marin", "질문");
    if (!body) return 1;
    std::cout << *body;
    return 0;
  }
  const auto plan = httpwire::transcription_body("gpt-transcribe", 2400);
  if (!plan) return 1;
  std::cout << "{\"prefix\":" << httpwire::json_quote(plan->prefix)
            << ",\"suffix\":" << httpwire::json_quote(plan->suffix) << "}";
}
