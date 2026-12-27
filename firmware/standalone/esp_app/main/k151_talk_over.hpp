// SPDX-License-Identifier: MIT
#pragma once
#include "talk_over.hpp"
#ifdef STACKCHAN_K151_LAN_VOICE
#include "lan_over.hpp"
#endif

namespace stackchan::standalone {
#ifdef STACKCHAN_K151_LAN_VOICE
// Used synchronously by the single audio owner during one guarded playback.
struct K151OverScope {
  explicit K151OverScope(lan::voice::OverInput* input);
  ~K151OverScope();
  K151OverScope(const K151OverScope&) = delete;
  K151OverScope& operator=(const K151OverScope&) = delete;
};
#endif
bool k151_hear_talk_over(TalkOver& ear, std::span<const int16_t, TalkOver::kBlock> mic,
                         std::span<const int16_t, TalkOver::kBlock> speaker);
}
