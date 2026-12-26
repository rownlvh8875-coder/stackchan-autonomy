// SPDX-License-Identifier: MIT
// Power and IO expander settings of the M5Stack StackChan firmware (stackchan.cc,
// Pmic and Aw9523, 28b9f0c8bd6acd81cb3c70f1a93c3e373b39d400), as also read back from
// this robot on 2026-11-21. Both chips lose them when the robot loses power, and
// the factory firmware does not run before ours.
#pragma once

#include <array>
#include <cstdint>

namespace stackchan::standalone {
enum class BoardChip : uint8_t { pmic, expander };

struct BoardSetting {
  BoardChip chip;
  uint8_t reg, mask, value;
};

// Voltages come before their switches, and pin directions and drive before levels.
// Left alone: the backlight switch, charging, the power key, and the amplifier's
// reset pin, which the audio port holds and releases itself.
inline constexpr std::array<BoardSetting, 12> kBoardSettings{{
    {BoardChip::pmic, 0x94, 0xff, 0x1c}, // ALDO3 3.3 V
    {BoardChip::pmic, 0x95, 0xff, 0x1c}, // ALDO4 3.3 V
    {BoardChip::pmic, 0x97, 0xff, 0x1c}, // BLDO2 3.3 V
    {BoardChip::pmic, 0x90, 0x3f, 0x3f}, // ALDO1-4, BLDO1-2 on
    {BoardChip::pmic, 0x30, 0x3f, 0x3f}, // voltage measurements on
    {BoardChip::expander, 0x05, 0xff, 0x0c},
    {BoardChip::expander, 0x04, 0xff, 0x18},
    {BoardChip::expander, 0x12, 0xff, 0xff},
    {BoardChip::expander, 0x13, 0xff, 0xff},
    {BoardChip::expander, 0x11, 0x10, 0x10}, // P0 push-pull
    {BoardChip::expander, 0x03, 0xff, 0x83}, // BOOST_EN, LCD and camera out of reset
    {BoardChip::expander, 0x02, 0xfb, 0x03}, // BUS_OUT_EN, touch out of reset
}};

// What each register held before, in the order above.
using BoardSetupBefore = std::array<uint8_t, kBoardSettings.size()>;

// Writes only what differs and reads it back. read(chip, reg, value&) and
// write(chip, reg, value) return false on a bus error.
template <typename Read, typename Write, typename Wait>
bool apply_board_settings(Read read, Write write, Wait wait_ms, BoardSetupBefore& before) {
  for (std::size_t i = 0; i < kBoardSettings.size(); ++i)
    if (!read(kBoardSettings[i].chip, kBoardSettings[i].reg, before[i])) return false;
  for (std::size_t i = 0; i < kBoardSettings.size(); ++i) {
    const auto& setting = kBoardSettings[i];
    const auto wanted =
        static_cast<uint8_t>((before[i] & ~setting.mask) | (setting.value & setting.mask));
    if (before[i] == wanted) continue;
    const bool levels = setting.chip == BoardChip::expander && setting.reg == 0x02;
    if (levels) wait_ms(5); // The touch chip's interrupt pin is an input by now.
    uint8_t seen{};
    if (!write(setting.chip, setting.reg, wanted) || !read(setting.chip, setting.reg, seen) ||
        seen != wanted) return false;
    if (levels && !(before[i] & 0x01)) wait_ms(300); // Touch chip start-up.
    else if (setting.chip == BoardChip::pmic) wait_ms(5);
  }
  return true;
}
} // namespace stackchan::standalone
