// SPDX-License-Identifier: MIT
#pragma once
#ifdef STACKCHAN_K151_LAN_VOICE
#include "k151_live_conversation.hpp"

namespace stackchan::standalone::lan::voice {
void start();
void stop();
void accept_one(unsigned station, unsigned mask, bool listening);
bool pending();
void reject();
void run(K151LiveConversation& live, PersistentGuard& ledger, const std::function<bool()>& allowed);
}
#endif
