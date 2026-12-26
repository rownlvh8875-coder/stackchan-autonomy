// SPDX-License-Identifier: MIT
// Runs core/talk_over.hpp over made-up answers. See echo_sim.py.
// Input: for every answer its number of 10 ms blocks, then microphone and loudspeaker
// samples in turn at 24 kHz. Output: the block that interrupted or -1, and how close it came.
#include "talk_over.hpp"

#include <cstdio>
#include <cstdlib>

using stackchan::standalone::TalkOver;

int main(int argc, char** argv) {
  TalkOver ear;
  if (argc > 1) ear.expect(static_cast<float>(std::atof(argv[1])));
  std::int32_t blocks = 0;
  std::array<std::int16_t, 2 * TalkOver::kBlock> both{};
  std::array<std::int16_t, TalkOver::kBlock> mic{}, speaker{};
  while (std::fread(&blocks, sizeof(blocks), 1, stdin) == 1) {
    ear.begin();
    int fired = -1;
    for (int block = 0; block < blocks; ++block) {
      if (std::fread(both.data(), 2, both.size(), stdin) != both.size()) return 1;
      for (std::size_t i = 0; i < mic.size(); ++i) {
        mic[i] = both[2 * i];
        speaker[i] = both[2 * i + 1];
      }
      if (block < 10) continue; // The microphone settles.
      if (ear.hear(mic, speaker) && fired < 0) fired = block;
    }
    std::printf("%d %d\n", fired, ear.most());
  }
}
