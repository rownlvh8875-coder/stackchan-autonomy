// SPDX-License-Identifier: MIT
// Owner settings written once over USB by the installer. Parsing only: no
// flash, USB or network I/O. The record holds the Wi-Fi password and API key
// in plain form, so anyone who can read this flash can read them.
#pragma once

#include "network_time_guard.hpp"
#include "standalone_core.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace stackchan::standalone {

struct DeviceSettings {
  bool paid_voice = false;
  bool follow_up = false;
  uint8_t turns_per_minute = 2;
};

enum class ProvisionLoad : uint8_t { absent, loaded, damaged };

class DeviceProvisionPort {
 public:
  virtual ~DeviceProvisionPort() = default;
  // The caller has verified the board. Secrets change only on `loaded`.
  virtual ProvisionLoad load(RuntimeSecrets& secrets, DeviceSettings& settings) = 0;
};

namespace provision {
inline constexpr size_t kSectorBytes = 4096;
inline constexpr std::array<uint8_t, 4> kMagic{'S', 'C', 'P', 'V'};
inline constexpr uint8_t kVersion = 1;
inline constexpr uint8_t kPaidVoice = 1, kFollowUp = 2;
inline constexpr uint8_t kMinTurnsPerMinute = 2, kMaxTurnsPerMinute = 6;
// magic, version, flags, speech model, turns per minute, three lengths, zero,
// SHA256 of the factory MAC, then SSID, password, key and CRC32.
inline constexpr size_t kHeaderBytes = 12, kBoardBytes = 32;
inline constexpr size_t kMaxBytes = kHeaderBytes + kBoardBytes + 32 + 64 + 220 + 4;

inline ProvisionLoad parse(std::span<const uint8_t> sector, std::span<const uint8_t, 32> board,
                           RuntimeSecrets& secrets, DeviceSettings& settings) {
  settings = {};
  if (sector.size() < kMaxBytes) return ProvisionLoad::damaged;
  if (std::ranges::all_of(sector, [](uint8_t b) { return b == 0xff; })) return ProvisionLoad::absent;
  const uint8_t flags = sector[5], speech = sector[6], per_minute = sector[7];
  const size_t ssid = sector[8], pass = sector[9], key = sector[10];
  const size_t body = kHeaderBytes + kBoardBytes + ssid + pass + key;
  if (!std::ranges::equal(kMagic, sector.first(kMagic.size())) || sector[4] != kVersion ||
      (flags & ~(kPaidVoice | kFollowUp)) || sector[11] || ssid > 32 || pass > 64 || key > 220 ||
      per_minute < kMinTurnsPerMinute || per_minute > kMaxTurnsPerMinute ||
      get32(sector, body) != crc32(sector.first(body)) ||
      !std::ranges::equal(board, sector.subspan(kHeaderBytes, kBoardBytes)) ||
      std::ranges::all_of(board, [](uint8_t b) { return b == 0; }) ||
      !std::ranges::all_of(sector.subspan(body + 4), [](uint8_t b) { return b == 0xff; }))
    return ProvisionLoad::damaged;
  const auto model = static_cast<SpeechModel>(speech);
  if (speech_model_name(model).empty()) return ProvisionLoad::damaged;
  const auto text = [&](size_t at, size_t size) {
    return std::string_view(reinterpret_cast<const char*>(sector.data() + at), size);
  };
  const size_t first = kHeaderBytes + kBoardBytes;
  if (!secrets.provision(sector.subspan(first, ssid), text(first + ssid, pass),
                         text(first + ssid + pass, key), true, model))
    return ProvisionLoad::damaged;
  settings = {(flags & kPaidVoice) != 0, (flags & kFollowUp) != 0, per_minute};
  return ProvisionLoad::loaded;
}
} // namespace provision
} // namespace stackchan::standalone
