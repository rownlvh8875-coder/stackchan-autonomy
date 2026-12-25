// SPDX-License-Identifier: MIT
// Packets of the two head servos (Feetech SCS series, big-endian registers).
// Written from the register map; no vendor code and no port access here.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace stackchan::standalone::servo {

inline constexpr uint8_t kYawId = 1, kPitchId = 2;
inline constexpr uint8_t kReadCommand = 2, kWriteCommand = 3;
inline constexpr uint8_t kTorque = 40, kGoal = 42, kFeedback = 56;
// Position, speed, load, voltage, temperature, two unused, moving.
inline constexpr std::size_t kFeedbackBytes = 11;

struct Packet {
  std::array<uint8_t, 14> bytes{};
  std::size_t size = 0;
  std::span<const uint8_t> view() const { return {bytes.data(), size}; }
};

inline uint8_t checksum(std::span<const uint8_t> body) {
  uint8_t sum = 0;
  for (const auto b : body) sum = static_cast<uint8_t>(sum + b);
  return static_cast<uint8_t>(~sum);
}

template <std::size_t N>
Packet packet(uint8_t id, uint8_t command, uint8_t address, const std::array<uint8_t, N>& data) {
  static_assert(N + 7 <= 14);
  Packet p;
  p.bytes = {0xff, 0xff, id, static_cast<uint8_t>(N + 3), command, address};
  std::copy(data.begin(), data.end(), p.bytes.begin() + 6);
  p.size = N + 7;
  p.bytes[p.size - 1] = checksum({p.bytes.data() + 2, N + 4});
  return p;
}

inline Packet torque(uint8_t id, bool on) {
  return packet<1>(id, kWriteCommand, kTorque, {static_cast<uint8_t>(on)});
}
// The servo itself moves to the position within the given time.
inline Packet go(uint8_t id, uint16_t position, uint16_t time_ms) {
  return packet<6>(id, kWriteCommand, kGoal,
                   {static_cast<uint8_t>(position >> 8), static_cast<uint8_t>(position),
                    static_cast<uint8_t>(time_ms >> 8), static_cast<uint8_t>(time_ms), 0, 0});
}
inline Packet ask(uint8_t id) {
  return packet<1>(id, kReadCommand, kFeedback, {static_cast<uint8_t>(kFeedbackBytes)});
}

struct Feedback {
  int position = 0;
  int load = 0;    // 0 to 1000, without its direction.
  int voltage = 0; // 0.1 V.
  int temperature = 0;
};

// Finds one complete reply of the servo with `data` bytes. Anything else on the
// line, such as an echo of the request, is skipped.
inline std::optional<std::span<const uint8_t>> reply(std::span<const uint8_t> line, uint8_t id, std::size_t data) {
  const std::size_t whole = data + 6;
  for (std::size_t at = 0; at + whole <= line.size(); ++at) {
    const auto p = line.subspan(at, whole);
    if (p[0] == 0xff && p[1] == 0xff && p[2] == id && p[3] == data + 2 &&
        p[whole - 1] == checksum(p.subspan(2, whole - 3))) return p.subspan(5, data);
  }
  return std::nullopt;
}

inline std::optional<Feedback> feedback(std::span<const uint8_t> line, uint8_t id) {
  const auto data = reply(line, id, kFeedbackBytes);
  if (!data) return std::nullopt;
  const auto word = [&](std::size_t i) { return (*data)[i] << 8 | (*data)[i + 1]; };
  Feedback f;
  f.position = word(0);
  f.load = word(4) & 0x3ff;
  f.voltage = (*data)[6];
  f.temperature = (*data)[7];
  return f;
}

} // namespace stackchan::standalone::servo
