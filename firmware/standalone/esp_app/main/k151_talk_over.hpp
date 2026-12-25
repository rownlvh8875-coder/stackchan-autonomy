// SPDX-License-Identifier: MIT
#pragma once
#include "talk_over.hpp"

namespace stackchan::standalone {
bool k151_hear_talk_over(TalkOver& ear, std::span<const int16_t, TalkOver::kBlock> mic,
                         std::span<const int16_t, TalkOver::kBlock> speaker);
}
