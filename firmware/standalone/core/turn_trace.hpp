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
  // times the connection was tried, body bytes sent (received for speech), a
  // number that tells one question from the next, and the loudest 20 ms of it.
  // Last come echo requests to the home router, sent, answered and mean time,
  // while waiting before the question and while it was handled, and then the
  // K151SpeakerStartupDiagnostic of the answer and how often it was tried. The
  // power chip readings are taken just before the amplifier starts. Then come its
  // status in standby before the first try, the flags that ended that try and its
  // boost setting (register 0x61). The next five are its status at power-on right
  // after its reset and after the driver's setup, and the raw supply, temperature
  // and output supply it measured itself (0x12 to 0x14) when a try ended.
  // The next four are the board registers found at power-on, a byte each: power chip
  // 0x90, 0x30, then 0x94, 0x95, 0x97, then expander 0x02 to 0x05, then 0x11 to 0x13.
  // The next four are the muted output test: result (1 cleared, 2 stayed, 3 other
  // fault, 4 failed), time on in us, and the status while on and after.
  // The next four are the whole time of each cloud stage and, within them, the time
  // spent opening connections. The next three are the driver volume of the answer
  // and, since the question ended, the pictures of the face drawn and the slowest one.
  // The last five are the head motors: head::Driver::State, both positions, and the
  // highest load and lowest voltage since power-on.
  enum class Part : uint8_t { stage, http, request, transport, bridge, audio_ms, tls, mbedtls,
    cert, sock, lookup_ms, connect_ms, connected, heap_free, heap_largest, signal, attempts, sent, turn, level,
    idle_sent, idle_got, idle_ms, busy_sent, busy_got, busy_ms,
    amp_stage, amp_exit, amp_flags, amp_settle_us, amp_tries,
    power_status, system_mv, battery_mv, usb_mv, battery_percent,
    amp_standby, amp_first_flags, amp_boost,
    amp_after_reset, amp_after_init, amp_vdd, amp_temp, amp_pvdd,
    board_power, board_ldo, board_pins, board_modes,
    amp_probe, amp_probe_us, amp_probe_on, amp_probe_off,
    stt_ms, gpt_ms, tts_ms, connecting_ms,
    volume, face_frames, face_slowest_ms,
    head_state, head_yaw, head_pitch, head_load, head_volts };
  static constexpr std::size_t kParts = 64;

  static void begin(uint32_t audio_ms, uint32_t level = 0) {
    const auto next = turn() + 1;
    for (auto& part : values_) part.store(0);
    set(Part::turn, next);
    values_[static_cast<std::size_t>(Part::audio_ms)].store(audio_ms);
    set(Part::level, level);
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
