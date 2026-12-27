// SPDX-License-Identifier: MIT
#pragma once
#ifdef STACKCHAN_K151_LAN_VOICE
#include "k151_live_conversation.hpp"

namespace stackchan::standalone::lan::voice {
void start();
void stop();
bool diagnostic_ready(int udp, unsigned station, unsigned mask, bool listening);
bool pending();
void reject();
struct OverPlayback {
  VoiceSpeakerPort& speaker;
  std::function<bool()> interrupted;
  std::function<bool()> show_playing;
};
void run(K151LiveConversation& live, PersistentGuard& ledger, const std::function<bool()>& allowed,
         OverPlayback output);
}
#endif
