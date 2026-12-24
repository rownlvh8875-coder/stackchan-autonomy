// SPDX-License-Identifier: MIT
// Remembers how far the latest question got and where it first failed.
// Numbers only: no audio, text, settings or server message.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace stackchan::standalone {

class TurnTrace final {
 public:
  // Stage: 1 transcribe, 2 respond, 3 synthesize, 4 play. The others hold the
  // first refusing source line of each layer, or 0. From tls on, the values
  // describe the latest connection: ESP-TLS error, mbedTLS error, certificate
  // flags, socket errno, name lookup and connect time, whether TLS was up, free
  // and largest internal heap before connecting, Wi-Fi signal in -dBm, how many
  // times the connection was tried, body bytes sent (received for speech), whether USB was
  // silenced meanwhile, and a number that tells one question from the next.
  enum class Part : uint8_t { stage, http, request, transport, bridge, audio_ms, tls, mbedtls,
    cert, sock, lookup_ms, connect_ms, connected, heap_free, heap_largest, signal, attempts, sent, usb_quiet, turn };
  static constexpr std::size_t kParts = 20;

  static void begin(uint32_t audio_ms) {
    const auto next = turn() + 1;
    for (auto& part : values_) part.store(0);
    set(Part::turn, next);
    values_[static_cast<std::size_t>(Part::audio_ms)].store(audio_ms);
  }
  static void set(Part part, uint32_t value) {
    values_[static_cast<std::size_t>(part)].store(value);
  }
  static void add(Part part, uint32_t value) {
    values_[static_cast<std::size_t>(part)].fetch_add(value);
  }
  static uint32_t turn() { return values_[static_cast<std::size_t>(Part::turn)].load(); }
  // Returns false so that a refusal can be recorded where it is returned.
  static bool refuse(Part part, uint32_t line = __builtin_LINE()) {
    uint32_t unset = 0;
    (void)values_[static_cast<std::size_t>(part)].compare_exchange_strong(unset, line);
    return false;
  }
  static std::array<uint32_t, kParts> read() {
    std::array<uint32_t, kParts> copy{};
    for (std::size_t i = 0; i < kParts; ++i) copy[i] = values_[i].load();
    return copy;
  }

 private:
  inline static std::array<std::atomic<uint32_t>, kParts> values_{};
};

} // namespace stackchan::standalone
