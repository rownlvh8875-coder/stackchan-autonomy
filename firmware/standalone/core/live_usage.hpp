// SPDX-License-Identifier: MIT
// Use of the free speech-to-speech service: 15 questions a minute and 1000 in
// any 24 hours, as the owner chose. Kept apart from the paid ledger, which keeps
// its own limits and record. Hourly counts keep each write small.
#pragma once

#include "standalone_core.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <numeric>
#include <optional>
#include <span>
#include <vector>

namespace stackchan::standalone {

class LiveUsage final {
 public:
  static constexpr std::size_t kPerMinute = 15, kPerDay = 1000;
  // The running hour and the 24 before it: never less than 24 hours.
  static constexpr std::size_t kHours = 25;
  static constexpr std::size_t kBytes = 4 + 8 + kHours * 2 + 4;

  static std::optional<LiveUsage> restore(std::span<const uint8_t> wire) {
    if (wire.size() != kBytes || wire[0] != 'L' || wire[1] != 'U' || wire[2] != 'S' || wire[3] != '1' ||
        get32(wire, kBytes - 4) != crc32(wire.first(kBytes - 4))) return std::nullopt;
    LiveUsage usage;
    usage.last_ = get64(wire, 4);
    for (std::size_t i = 0; i < kHours; ++i) usage.counts_[i] = get16(wire, 12 + 2 * i);
    if (usage.used() > kPerDay || (usage.used() && usage.last_ < kEarliest)) return std::nullopt;
    // LUS1 already on devices stores hourly counts, not individual timestamps.
    // Conservatively date possible recent uses at the last charge. This also
    // covers a minute spanning two hours, without breaking factory rollback.
    const auto possible = usage.counts_[0] + (usage.last_ % 3600 < 60 ? usage.counts_[1] : 0);
    usage.next_ = std::min<std::size_t>(possible, kPerMinute);
    std::fill_n(usage.recent_.begin(), usage.next_, usage.last_);
    usage.next_ %= kPerMinute;
    return usage;
  }
  std::vector<uint8_t> serialize() const {
    std::vector<uint8_t> wire{'L', 'U', 'S', '1'};
    put64(wire, last_);
    for (const auto count : counts_) put16(wire, count);
    put32(wire, crc32(wire));
    return wire;
  }

  // Empty when the clock cannot be trusted. Zero when a question may start.
  std::optional<uint32_t> wait_seconds(uint64_t now) const {
    if (faulted_ || now < kEarliest || now < last_) return std::nullopt;
    uint32_t wait = 0;
    const auto minute = recent_[next_]; // The oldest of the last fifteen.
    if (minute && now - minute < 60) wait = static_cast<uint32_t>(60 - (now - minute));
    const auto later = moved_to(now);
    if (later.used() >= kPerDay) {
      std::size_t oldest = kHours - 1;
      while (!later.counts_[oldest]) --oldest;
      const uint64_t free_at = (now / 3600 - oldest + kHours) * 3600;
      wait = std::max(wait, static_cast<uint32_t>(free_at - now));
    }
    return wait;
  }
  using Commit = std::function<bool(std::span<const uint8_t>)>;
  bool reserve(uint64_t now, bool trusted_clock, const Commit& persist) {
    if (!trusted_clock || !persist || wait_seconds(now) != 0) return false;
    auto next = moved_to(now);
    ++next.counts_[0];
    next.last_ = now;
    next.recent_[next.next_] = now;
    next.next_ = (next.next_ + 1) % kPerMinute;
    if (!persist(next.serialize())) {
      faulted_ = true; // Unknown storage result: blocked until the next start reads it.
      return false;
    }
    *this = next;
    return true;
  }
  bool faulted() const { return faulted_; }
  uint32_t used() const { return std::accumulate(counts_.begin(), counts_.end(), 0U); }

 private:
  static constexpr uint64_t kEarliest = 1'600'000'000ULL;
  LiveUsage moved_to(uint64_t now) const {
    auto moved = *this;
    const uint64_t hours = now / 3600 - last_ / 3600;
    const auto shift = static_cast<std::size_t>(std::min<uint64_t>(hours, kHours));
    std::shift_right(moved.counts_.begin(), moved.counts_.end(), static_cast<std::ptrdiff_t>(shift));
    std::fill_n(moved.counts_.begin(), shift, uint16_t{0});
    return moved;
  }
  uint64_t last_ = 0;
  std::array<uint16_t, kHours> counts_{}; // The hour of last_ comes first.
  std::array<uint64_t, kPerMinute> recent_{}; // Memory only.
  std::size_t next_ = 0;
  bool faulted_ = false;
};

} // namespace stackchan::standalone
