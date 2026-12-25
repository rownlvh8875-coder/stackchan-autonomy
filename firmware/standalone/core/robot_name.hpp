// SPDX-License-Identifier: MIT
#pragma once

#include <array>

namespace stackchan::standalone {

// How the robot's name may sound, in the phoneme letters of the MultiNet 7
// English model (esp-sr tool/multinet_g2p.py): q=JH p=CH n=AA c=AH m=IY g=IH
// o=UW w=UH k=ER d=EY h=HH.
struct NameSound {
  const char* label;
  const char* phonemes;
};
inline constexpr std::array kNameSounds{
    NameSound{"JABIS", "qnBmS"},     NameSound{"JABISU", "qnBmSw"},   NameSound{"JABISOO", "qnBmSo"},
    NameSound{"JABISA", "qnBmSc"},   NameSound{"JAHBIS", "qcBmS"},    NameSound{"JABBIS", "qnBgS"},
    NameSound{"CHABIS", "pnBmS"},    NameSound{"CHAPIS", "pnPmS"},    NameSound{"JAVIS", "qnVmS"},
    NameSound{"JARVIS", "qnRVcS"},
};
// Of 1. Lower hears the name more often, and other words too.
inline constexpr float kNameThreshold = 0.2F;

} // namespace stackchan::standalone
