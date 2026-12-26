// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

namespace stackchan::standalone::speaker {

// The owner's ten loudness steps on the codec driver's 0 to 100 scale, about
// 3 dB apart. The factory firmware starts at 70 of 100, so step 7 is the default.
inline constexpr uint8_t kMinLevel = 1, kDefaultLevel = 7, kMaxLevel = 10;
inline constexpr int kBenchVolume = 10; // Hardware trials stay at the first, quiet setting.

inline constexpr bool valid(unsigned level) { return level >= kMinLevel && level <= kMaxLevel; }
inline constexpr int driver_volume(uint8_t level) { return 30 + 6 * level; }
static_assert(driver_volume(kDefaultLevel) == 72 && driver_volume(kMaxLevel) == 90);

} // namespace stackchan::standalone::speaker
