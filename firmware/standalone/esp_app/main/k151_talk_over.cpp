// SPDX-License-Identifier: MIT
// This runs a hundred times a second beside the loudspeaker. The rest of the
// firmware is compiled for debugging, which takes far longer, so this
// file alone is optimized (see CMakeLists.txt).
#include "k151_talk_over.hpp"
#ifdef STACKCHAN_K151_LAN_VOICE
#include "audio_wipe.hpp"
#include <esp_timer.h>
#endif

namespace stackchan::standalone {
#ifdef STACKCHAN_K151_LAN_VOICE
namespace { lan::voice::OverInput* trial = nullptr; }
K151OverScope::K151OverScope(lan::voice::OverInput* input) { trial = input; }
K151OverScope::~K151OverScope() { trial = nullptr; }
#endif
bool k151_hear_talk_over(TalkOver& ear, std::span<const int16_t, TalkOver::kBlock> mic,
                         std::span<const int16_t, TalkOver::kBlock> speaker) {
#ifdef STACKCHAN_K151_LAN_VOICE
  if (trial) {
    std::array<int16_t,TalkOver::kBlock> local;
    ScopedPcmWipe wipe{local};
    std::copy(mic.begin(),mic.end(),local.begin());
    trial->mix(local,speaker,static_cast<uint64_t>(esp_timer_get_time()/1000));
    return ear.hear(local,speaker);
  }
#endif
  return ear.hear(mic, speaker);
}
} // namespace stackchan::standalone
