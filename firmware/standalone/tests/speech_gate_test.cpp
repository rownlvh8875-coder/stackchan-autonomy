// SPDX-License-Identifier: MIT
#include "sound_backlog.hpp"
#include "speech_gate.hpp"

#undef NDEBUG
#include <array>
#include <cassert>
#include <cmath>
#include <random>

using namespace stackchan::standalone;
using Step = SpeechGate::Step;

int main() {
  std::mt19937 random(1);
  std::array<int16_t, 512> pcm{};
  std::normal_distribution<float> unit(0, 1);
  // Room noise with an offset, optionally with a 600 Hz tone as a voice.
  const auto room = [&](float noise, float voice) {
    for (std::size_t i = 0; i < pcm.size(); ++i)
      pcm[i] = int16_t(400 + noise * unit(random) + voice * std::sin(float(i) * 0.2356F));
    return std::span<const int16_t>(pcm);
  };
  SpeechGate gate;
  for (unsigned i = 0; i + 1 < SpeechGate::kQuietChunks; ++i) assert(gate.next(room(60, 0)) == Step::listen);
  assert(gate.next(room(60, 0)) == Step::rest_begins);
  for (int i = 0; i < 2000; ++i) assert(gate.next(room(60, 0)) == Step::rest); // A minute.
  assert(gate.prefix_chunks() == 4);
  assert(gate.next(room(60, 1000)) == Step::listen); // At once.
  for (unsigned i = 0; i + 1 < SpeechGate::kQuietChunks; ++i) assert(gate.next(room(60, 0)) == Step::listen);
  assert(gate.next(room(60, 0)) == Step::rest_begins && gate.next(room(60, 0)) == Step::rest);
  gate.wake();
  assert(gate.next(room(60, 0)) == Step::listen);
  // A louder fan is listened to at first and becomes the new silence.
  int listened = 0;
  for (int i = 0; i < 3000; ++i) listened += gate.next(room(300, 0)) == Step::listen;
  assert(listened > 100 && listened < 1200 && gate.next(room(300, 0)) == Step::rest);
  assert(gate.prefix_chunks() == 7);
  assert(gate.next(room(300, 3000)) == Step::listen);
  // Digital silence, then the smallest noise.
  SpeechGate silent;
  std::array<int16_t, 512> zero{};
  for (int i = 0; i < 50; ++i) (void)silent.next(zero);
  assert(silent.next(zero) == Step::rest);
  assert(silent.next(room(1, 0)) == Step::rest && silent.next({}) == Step::rest);
  // The microphone's own silence at every start does not make the room loud.
  for (int i = 0; i < 8; ++i) (void)gate.next(zero);
  gate.wake();
  for (int i = 0; i < 8; ++i) (void)gate.next(zero);
  for (int i = 0; i < 1000; ++i) (void)gate.next(room(60, 0)); // Also after an earlier mistake.
  gate.wake();
  for (int i = 0; i < 8; ++i) (void)gate.next(zero);
  const auto before = gate.loud_chunks();
  for (int i = 0; i < 100; ++i) (void)gate.next(room(60, 0));
  assert(gate.loud_chunks() == before && gate.next(room(60, 1000)) == Step::listen && gate.loud_chunks() == before + 1);

  SoundBacklog backlog;
  backlog.push(zero);
  assert(backlog.size() == 0 && backlog.front().empty()); // Not opened.
  assert(backlog.open(2));
  for (int16_t i = 0; i < int16_t(SoundBacklog::kChunks) + 2; ++i) backlog.push(std::array<int16_t, 2>{i, int16_t(-i)});
  assert(backlog.size() == SoundBacklog::kChunks && backlog.front()[0] == 2);
  backlog.push(zero); // Another size is refused.
  assert(backlog.front()[0] == 2);
  const auto used = backlog.front();
  backlog.pop();
  assert(used[0] == 0 && used[1] == 0 && backlog.front()[1] == -3); // Erased.
  backlog.keep(2);
  assert(backlog.size() == 2 && backlog.front()[0] == int(SoundBacklog::kChunks));
  backlog.close();
  assert(backlog.size() == 0 && backlog.front().empty());
}
