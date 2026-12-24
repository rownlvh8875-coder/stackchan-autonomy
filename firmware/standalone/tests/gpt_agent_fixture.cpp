// SPDX-License-Identifier: MIT
// Print the exact first-turn agent request for the PC preflight fixture.
#include "gpt_agent.hpp"
#include <iostream>

using namespace stackchan::standalone;
struct Empty final : AtomicKv {
  ReadValue read(std::string_view, size_t) override { return {ReadCode::missing, {}}; }
  bool commit(std::string_view, std::span<const uint8_t>) override { return false; }
} store;

int main() {
  GptAgent robot;
  robot.attach(store);
  const auto body = robot.request_body("gpt-6-luna", "QUESTION", 1, 1798087080);
  if (!body) return 1;
  std::cout << *body;
}
