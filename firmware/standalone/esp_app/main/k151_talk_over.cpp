// SPDX-License-Identifier: MIT
// This runs a hundred times a second beside the loudspeaker. The rest of the
// firmware is compiled for debugging, which takes far longer, so this
// file alone is optimized (see CMakeLists.txt).
#include "k151_talk_over.hpp"

namespace stackchan::standalone {
bool k151_hear_talk_over(TalkOver& ear, std::span<const int16_t, TalkOver::kBlock> mic,
                         std::span<const int16_t, TalkOver::kBlock> speaker) {
  return ear.hear(mic, speaker);
}
} // namespace stackchan::standalone
