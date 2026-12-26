// SPDX-License-Identifier: MIT
// Prints the setup message that the robot would send now, for live_probe.py. No notes,
// one made-up exchange. g++ -std=c++20 -I../../core live_setup_dump.cpp -o dump
#include "gpt_agent.hpp"

#include <iostream>

using namespace stackchan::standalone;

struct NoNotes final : AtomicKv {
  ReadValue read(std::string_view, size_t) override { return {ReadCode::missing, {}}; }
  bool commit(std::string_view, std::span<const uint8_t>) override { return true; }
};

int main(int argc, char**) {
  NoNotes notes;
  GptAgent agent;
  agent.attach(notes);
  agent.live_answered("호주의 수도는 어디야?", "캔버라예요.", 1000, 100);
  // Any argument: as over a slow link.
  std::cout << *agent.live_setup("gemini-4-live", "Puck", 30'000, 1'798'245'900, argc > 1);
}
