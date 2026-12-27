// SPDX-License-Identifier: MIT
// The sender never chooses a flash address. Both slots reserve a final sector;
// the one in OTA1 holds the original provision record even while OTA0 runs.
#pragma once
#include "lan_diag.hpp"
#include <string_view>

namespace stackchan::standalone::lan::update {
constexpr uint16_t port = 45153;
constexpr uint32_t slot_bytes = 0x4f0000, sector = 4096, max_image = slot_bytes - sector;
constexpr size_t prefix_bytes = 69, signature_bytes = 64;
constexpr size_t header_bytes = prefix_bytes + signature_bytes;
constexpr unsigned window = 16;
constexpr uint32_t address(unsigned slot) { return slot == 0 ? 0x20000 : 0x510000; }
constexpr bool slot_ok(unsigned index, uint32_t offset, uint32_t size) {
  return index < 2 && offset == address(index) && size == slot_bytes;
}
inline bool version_ok(std::string_view s) {
  return s.size() == 12 && s.find_first_not_of("0123456789abcdef") == s.npos;
}
struct Request {
  char op{};
  std::array<char,12> target{};
  uint32_t size{};
  std::array<uint8_t,32> sha{};
  // JOT1 | time | operation | current | target | size | sha256 | ECDSA r||s.
  // The signature also covers the fresh server challenge.
  bool parse(std::span<const uint8_t> h, std::string_view current, int64_t now) {
    if (h.size() != header_bytes || std::memcmp(h.data(),"JOT1",4) || !version_ok(current)) return false;
    const auto age = now - get32(h.data()+4);
    if (now <= 0 || age < -12 || age > 12 || std::memcmp(h.data()+9,current.data(),12)) return false;
    op = char(h[8]);
    std::memcpy(target.data(),h.data()+21,target.size());
    size = get32(h.data()+33);
    std::copy_n(h.data()+37,sha.size(),sha.begin());
    const std::string_view next(target.data(),target.size());
    const bool blank = std::all_of(sha.begin(),sha.end(),[](uint8_t x){return !x;});
    if (op == 'S' || op == 'C') return next == current && !size && blank;
    return op == 'I' && version_ok(next) && current != next && !blank &&
           size >= sector && size <= max_image && size % 16 == 0;
  }
  bool first_block(std::span<const uint8_t> b) const {
    // ESP32-S3 header, SHA footer flag, esp_app_desc magic, version and project.
    constexpr char project[] = "k151_conversation_review";
    return b.size() == sector && b[0] == 0xe9 && b[1] && b[1] <= 16 && b[12] == 9 &&
           !b[13] && b[23] == 1 && get32(b.data()+32) == 0x3254cdab &&
           !std::memcmp(b.data()+48,target.data(),12) && b[60] == 0 &&
           !std::memcmp(b.data()+80,project,sizeof(project));
  }
};
} // namespace stackchan::standalone::lan::update
