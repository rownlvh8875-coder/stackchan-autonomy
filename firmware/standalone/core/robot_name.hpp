// SPDX-License-Identifier: MIT
// How the robot's Korean name, 자비스, sounds to the English phrase recognizer.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace stackchan::standalone {

struct NameSound {
  const char* label;    // Only a name for the list.
  const char* phonemes; // The recognizer's own one-letter sounds.
  float least;          // Score from which the name counts as heard, of 1.
};

// Letters of the MultiNet 7 English model (esp-sr tool/multinet_g2p.py): p=CH
// q=JH n=AA c=AH m=IY g=IH h=HH d=EY. Chosen by measurement on the robot, not by
// spelling: it hears the start of 자비스 as "ch" and the end as "z" or "s". With
// "j" at the start, ordinary Korean speech scored higher than the name.
// docs/GPT_AGENT.ko.md has the numbers.
inline constexpr float kNameAlone = 0.11F;
inline constexpr float kNameCalled = 0.1F; // 헤이 자비스: longer, so rarer in other speech.
inline constexpr std::array kNameSounds{
    NameSound{"CHABIZ", "pnBmZ", kNameAlone},      NameSound{"CHUBIZ", "pcBmZ", kNameAlone},
    NameSound{"CHABISA", "pnBmSc", kNameAlone},    NameSound{"CHUBISA", "pcBmSc", kNameAlone},
    NameSound{"CHABISS", "pnBgS", kNameAlone},     NameSound{"CHUBISS", "pcBgS", kNameAlone},
    NameSound{"CHABIS", "pnBmS", kNameAlone},      NameSound{"CHUBIS", "pcBmS", kNameAlone},
    NameSound{"CHAPIS", "pnPmS", kNameAlone},      NameSound{"HEY JABIZ", "hdqnBmZ", kNameCalled},
    NameSound{"HEY JABIS", "hdqnBmS", kNameCalled}, NameSound{"HEY JABISA", "hdqnBmSc", kNameCalled},
    NameSound{"HEY JUBIZ", "hdqcBmZ", kNameCalled},
};
// The recognizer reports a phrase from here on; `least` decides.
inline constexpr float kNameThreshold = 0.08F;

// For tuning with real voices: how often the name was heard, how often something
// only came near it, and the last score in thousandths. Numbers only, no sound.
struct NameScores {
  static inline std::atomic<uint32_t> heard{0}, near{0}, last{0};
  static void note(bool name, float score) {
    last.store(static_cast<uint32_t>(score * 1000));
    (name ? heard : near).fetch_add(1);
  }
};

} // namespace stackchan::standalone
