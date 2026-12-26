// SPDX-License-Identifier: MIT
// Remembers the first source line at which each layer ended a conversation.
// Numbers only: no settings, audio, text or network data.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace stackchan::standalone {

class EndTrace final {
 public:
  enum class Part : uint8_t { loop, wake, turn, network, codec, runtime, gap_ms };
  static constexpr std::size_t kParts = 7;

  static void clear() {
    for (auto& part : first_) part.store(0);
  }
  static void note(Part part, unsigned value) {
    uint32_t unset = 0;
    (void)first_[static_cast<std::size_t>(part)].compare_exchange_strong(unset, value);
  }
  static std::array<uint32_t, kParts> read() {
    std::array<uint32_t, kParts> values{};
    for (std::size_t i = 0; i < kParts; ++i) values[i] = first_[i].load();
    return values;
  }

 private:
  inline static std::array<std::atomic<uint32_t>, kParts> first_{};
};

} // namespace stackchan::standalone
