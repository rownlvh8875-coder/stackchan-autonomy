// SPDX-License-Identifier: MIT
// One authenticated, fixed-size request for a read-only numerical snapshot.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>

namespace stackchan::standalone::lan {
constexpr uint16_t port = 45151;
constexpr std::size_t nonce_size = 12, tag_size = 16;
constexpr std::size_t header = 4 + nonce_size, body = 10, request_size = header + body + tag_size;
constexpr std::size_t max_text = 928;
constexpr std::array<uint8_t, 4> query{'J','D','Q','1'}, reply{'J','D','R','1'};

inline uint32_t get32(const uint8_t* p) {
  return uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | uint32_t{p[3]};
}

inline bool local(uint32_t address) {
  return address >> 24 == 10 || address >> 20 == 0xac1 || address >> 16 == 0xc0a8;
}

inline bool neighbor(uint32_t source, uint32_t station, uint32_t mask) {
  return local(source) && local(station) && mask && source != station &&
         (source & mask) == (station & mask) && (source & ~mask) && (source | mask) != UINT32_MAX;
}

// The decrypted request holds seconds, source IPv4 and source port, all big endian.
// At most four accepted requests per second, within +/- 12 seconds of trusted time.
class Gate {
 public:
  bool accept(std::span<const uint8_t, body> plain, std::span<const uint8_t, nonce_size> nonce,
              uint32_t source, uint16_t from, int64_t now_s, int64_t now_ms) {
    const int64_t age = now_s - get32(plain.data());
    if (now_s <= 0 || age < -12 || age > 12 || last_ms_ + 250 > now_ms ||
        get32(plain.data() + 4) != source || !from || (plain[8] * 256 + plain[9]) != from)
      return false;
    for (const auto& seen : recent_)
      if (std::equal(nonce.begin(), nonce.end(), seen.begin())) return false;
    std::copy(nonce.begin(), nonce.end(), recent_[next_].begin());
    next_ = (next_ + 1) % recent_.size();
    last_ms_ = now_ms;
    return true;
  }
 private:
  std::array<std::array<uint8_t, nonce_size>, 112> recent_{};
  std::size_t next_ = 0;
  int64_t last_ms_ = -250;
};
} // namespace stackchan::standalone::lan
