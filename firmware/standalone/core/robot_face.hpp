// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace stackchan::standalone {

// Chosen by the model from this fixed list and drawn only on the LCD.
enum class RobotFace : uint8_t { neutral, happy, sad, surprised, thinking };

inline constexpr std::array<std::string_view, 5> kRobotFaceNames{
    "neutral", "happy", "sad", "surprised", "thinking"};

inline constexpr std::optional<RobotFace> robot_face(std::string_view name) {
  for (std::size_t i = 0; i < kRobotFaceNames.size(); ++i)
    if (kRobotFaceNames[i] == name) return static_cast<RobotFace>(i);
  return std::nullopt;
}

} // namespace stackchan::standalone
