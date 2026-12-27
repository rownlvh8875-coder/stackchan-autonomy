// SPDX-License-Identifier: MIT
// Made-up voices through a made-up room. No recording and no device.
#include "ear_align.hpp"
#include "talk_over.hpp"

#undef NDEBUG
#include <cassert>
#include <iostream>
#include <random>
#include <vector>

using namespace stackchan::standalone;

namespace {
constexpr float kPi = 3.14159265F;
constexpr std::size_t kRate = 24000;

// Syllables of a buzzing voice with moving formants and pauses between words.
std::vector<float> voice(float pitch, unsigned seed, float seconds) {
  std::mt19937 random(seed);
  std::uniform_real_distribution<float> any(0, 1);
  std::vector<float> out(static_cast<std::size_t>(seconds * kRate));
  float phase = 0;
  for (std::size_t at = 0; at < out.size();) {
    const auto length = static_cast<std::size_t>((0.12F + 0.12F * any(random)) * kRate);
    const float first = 350 + 500 * any(random), second = 1100 + 1400 * any(random), tone = pitch * (0.9F + 0.2F * any(random));
    const bool pause = any(random) < 0.2F;
    for (std::size_t i = 0; i < length && at < out.size(); ++i, ++at) {
      phase += tone / kRate;
      phase -= std::floor(phase);
      if (pause) continue;
      const float envelope = std::sin(kPi * static_cast<float>(i) / static_cast<float>(length));
      float sum = 0;
      for (int h = 1; h * tone < 6000; ++h) {
        const float f = static_cast<float>(h) * tone;
        const float gain = 1 / (1 + std::pow((f - first) / 150, 2.0F)) + 0.5F / (1 + std::pow((f - second) / 250, 2.0F)) + 0.02F;
        sum += gain * std::sin(2 * kPi * phase * static_cast<float>(h));
      }
      out[at] = sum * envelope;
    }
  }
  float power = 0;
  for (const float v : out) power += v * v;
  const float scale = 1 / std::sqrt(power / static_cast<float>(out.size()));
  for (float& v : out) v *= scale;
  return out;
}

struct Scene {
  float user = 0;     // Level of the other voice against the echo; 0 for nobody.
  float from = 4;     // Seconds.
  float noise = 5;    // Steady noise of the room.
  float louder = 1;   // The echo from the fifth second on.
  int moved = 0;      // Samples by which the echo comes later or earlier.
  float fundamental = 0; // Low note accompanying a quiet vowel.
  bool short_vowels = false;
};
int16_t whole(float v) { return static_cast<int16_t>(std::clamp(v, -32768.0F, 32767.0F)); }

// Milliseconds until it noticed somebody, counted from their first word. -1 if never.
int run(TalkOver& ear, const Scene& scene, unsigned seed) {
  const auto robot = voice(210, seed, scene.short_vowels ? 3.5F : 9.F), other = voice(120, seed + 50, 3);
  std::mt19937 random(seed);
  std::normal_distribution<float> hiss(0, 1);
  // The way from the loudspeaker to the microphone, with a few reflections.
  const std::pair<std::size_t, float> paths[]{{30, 1.0F}, {200, 0.5F}, {900, -0.35F}, {2300, 0.25F}, {4100, 0.12F}};
  std::array<int16_t, TalkOver::kBlock> mic{}, speaker{};
  const auto start = static_cast<std::size_t>(scene.from * kRate);
  ear.begin();
  for (std::size_t at = 0; at + mic.size() <= robot.size(); at += mic.size()) {
    for (std::size_t i = 0; i < mic.size(); ++i) {
      const auto n = at + i;
      float echo = 0;
      for (const auto& [usual, gain] : paths)
        if (const auto late = static_cast<std::size_t>(static_cast<int>(usual) + scene.moved); n >= late) echo += gain * std::tanh(robot[n - late] / 2) * 2;
      if (n > 5 * kRate) echo *= scene.louder;
      float extra = 0;
      if (scene.short_vowels && n >= start) {
        // A 100 ms vowel followed by a 100 ms gap, with two harmonics.
        const auto t = (n - start) % (kRate / 5);
        const float envelope = std::max(0.F, std::sin(2 * kPi * t * 5 / kRate));
        const float p = 2 * kPi * (150 + seed % 8 * 10) * ((n - start) % kRate) / kRate;
        extra = scene.user * envelope * (std::sin(p) + 0.65F * std::sin(3*p) + 0.45F * std::sin(7*p));
      } else if (scene.user > 0 && n >= start && n - start < other.size()) {
        const float note = std::sin(2 * kPi * 190.0F * ((n - start) % kRate) / kRate);
        extra = scene.user * (other[n - start] + scene.fundamental * note);
      }
      mic[i] = whole(2000 * (echo + extra) + scene.noise * hiss(random));
      speaker[i] = whole(3000 * robot[n]);
    }
    if (ear.hear(mic, speaker))
      return at < start ? -2 : static_cast<int>((at - start) / (kRate / 1000));
  }
  return -1;
}
} // namespace

int main() {
  // Leave room within 1.2 s to drain the speaker and qualify fresh
  // speech. Neither the preceding echo nor a single short peak suffices.
  unsigned in_time = 0;
  for (unsigned seed = 1; seed <= 20; ++seed) {
    for (float gain : {0.F, 0.35F, 0.5F}) {
      TalkOver ear;
      ear.expect(500);
      const int ms = run(ear, {.user = gain, .from = 2.F, .noise = 80, .short_vowels = true}, seed);
      if (!gain) assert(ms == -1);
      else {
        assert(ms == -1 || ms >= 100);
        in_time += ms >= 100 && ms <= 700;
      }
    }
  }
  std::cout << in_time << " of 40 short vowels noticed by 700 ms" << std::endl;
  assert(in_time >= 15);
  {
    // The optional filter reuses the detector's FFT. Its inverse transform
    // must not alter the next decision or expose the microphone on its own.
    InterruptionLead lead;
    assert(lead.prepare(QuestionCapture::allocate_host_pcm, [] { return uint64_t{1000}; }));
    TalkOver reference, direct;
    direct.attach(lead);
    assert(run(reference, {}, 21) == -1 && run(direct, {}, 21) == -1);
    lead.begin();
    const int cut = run(direct, {.user = 1}, 1);
    assert(cut >= 0 && cut == run(reference, {.user = 1}, 1));
    direct.clear_input();
    lead.seal(5);
    size_t samples = 0, audible = 0;
    const size_t ms = lead.consume(5, [](size_t) {}, [&](auto block) {
      samples += block.size();
      for (auto s : block) audible += std::abs(int(s)) > 100;
      return true;
    });
    assert(ms && ms <= 1200 && samples == ms * 24 && audible > 240);
    assert(!lead.active());
  }
  unsigned noticed = 0, tried = 0;
  for (unsigned seed = 1; seed <= 6; ++seed) {
    for (const float noise : {5.0F, 100.0F, 400.0F}) {
      TalkOver ear;
      // The robot never interrupts itself, also not in a noisy room.
      assert(run(ear, {.noise = noise}, seed) == -1);
      assert(ear.most() < ear.enough());
      assert(run(ear, {.noise = noise, .louder = 1.2F}, seed + 10) == -1);
    }
    for (const float user : {2.0F, 1.0F}) {
      TalkOver ear;
      assert(run(ear, {}, seed + 20) == -1); // It has heard the robot before.
      const int ms = run(ear, {.user = user}, seed);
      assert(ms != -2);
      ++tried;
      noticed += ms >= 100 && ms <= 1000;
    }
  }
  std::cout << noticed << " of " << tried << " noticed\n";
  assert(noticed == tried);
  // Every answer starts at a slightly different place. The better the filter had
  // fitted, the easier it took its own echo for somebody else.
  unsigned mistaken = 0; // 3 before the usual rest had a floor.
  for (unsigned seed = 1; seed <= 6; ++seed) {
    TalkOver ear;
    ear.expect(350);
    for (const int moved : {0, 0, 0, 0, -20, 20, 0, -20, 20, 0})
      mistaken += run(ear, {.moved = moved}, seed * 100 + static_cast<unsigned>(moved + 30)) != -1;
  }
  std::cout << mistaken << " of 60 mistaken\n";
  assert(mistaken <= 1);
  // A steady low fundamental without higher speech bands cannot interrupt.
  TalkOver hum(TalkOver::Settings{.warm_up = 0});
  hum.begin();
  std::array<int16_t, TalkOver::kBlock> bass{}, silent{};
  for (std::size_t i = 0; i < bass.size(); ++i)
    bass[i] = whole(1500.0F * std::sin(2 * kPi * 200 * i / kRate));
  for (int n = 0; n < 300; ++n)
    assert(!hum.hear(n < 150 ? silent : bass, silent));
  // A quiet voiced sound needs both its fundamental and an audible
  // upper formant. A brief pair of them is insufficient. Motor motion
  // must also clear this evidence before the next syllable.
  TalkOver faint(TalkOver::Settings{.warm_up = 0});
  faint.begin();
  auto vowel = silent;
  for (std::size_t i = 0; i < vowel.size(); ++i)
    vowel[i] = whole(220 * std::sin(2 * kPi * 200 * i / kRate) +
                     140 * std::sin(2 * kPi * 1000 * i / kRate));
  for (int n = 0; n < 150; ++n) assert(!faint.hear(silent, silent));
  for (int n = 0; n < 7; ++n) assert(!faint.hear(vowel, silent));
  faint.motors(true);
  for (int n = 0; n < 20; ++n) assert(!faint.hear(vowel, silent));
  faint.motors(false);
  for (int n = 0; n < 8; ++n) assert(!faint.hear(vowel, silent));
  bool detected = false;
  for (int n = 0; n < 10; ++n) detected |= faint.hear(vowel, silent);
  assert(detected);
  // With a masked formant only the second half of the vowel clears
  // both bands. The fundamental alone still cannot trigger a stop.
  auto masked = silent;
  for (std::size_t i = 0; i < masked.size(); ++i)
    masked[i] = whole(248 * std::sin(2 * kPi * 200 * i / kRate));
  faint.begin();
  for (int n = 0; n < 150; ++n) assert(!faint.hear(silent, silent));
  for (int n = 0; n < 8; ++n) assert(!faint.hear(masked, silent));
  detected = false;
  for (int n = 0; n < 8; ++n) detected |= faint.hear(vowel, silent);
  assert(detected);
  // A short broadband click in the pause between words is not speech.
  TalkOver click(TalkOver::Settings{.warm_up = 0});
  click.begin();
  auto burst = silent;
  std::mt19937 rng(77);
  for (auto& sample : burst) sample = static_cast<int16_t>(int(rng() % 4001) - 2000);
  for (int n = 0; n < 240; ++n)
    assert(!click.hear(n >= 160 && n < 166 ? burst : silent, silent));
  // A broadband rustle in a pause can outlast the click guard. It has
  // no speech harmonics, even at the gain used for a quiet question.
  TalkOver rustle(TalkOver::Settings{.warm_up = 0});
  rustle.expect(110);
  rustle.begin();
  for (int n = 0; n < 240; ++n) {
    for (auto& sample : burst) sample = static_cast<int16_t>(int(rng() % 1601) - 800);
    assert(!rustle.hear(n >= 160 && n < 177 ? burst : silent, silent));
  }
  // While the head turns nobody can interrupt, and then again.
  TalkOver head;
  assert(run(head, {}, 21) == -1);
  head.motors(true);
  assert(run(head, {.user = 1}, 1) == -1 && head.most() == 0);
  head.motors(false);
  assert(run(head, {.user = 1}, 1) >= 0);
  // A nearby speaker can be far quieter than the robot at its own microphone.
  // Calibrate to the question. Count early detections and reject self-stops.
  unsigned soft = 0;
  for (unsigned seed = 1; seed <= 10; ++seed) {
    TalkOver ear;
    ear.expect(500);
    assert(run(ear, {}, seed + 20) == -1);
    const int ms = run(ear, {.user = 0.25F}, seed);
    assert(ms != -2);
    soft += ms >= 0 && ms <= 1200;
  }
  std::cout << soft << " of 10 quiet voices noticed by 1.2 s\n";
  // Detect brief vowels even when adjacent consonants fall below the
  // ordinary two-band threshold. Keep a margin for library differences.
  assert(soft >= 9);
  // A quiet vowel can retain its fundamental even when the speaker
  // masks its formants for all but a few blocks of the first syllable.
  unsigned early = 0;
  for (unsigned seed = 81; seed <= 100; ++seed) {
    TalkOver ear;
    ear.expect(315);
    assert(run(ear, {}, seed + 20) == -1);
    const int ms = run(ear, {.user = 0.17F, .fundamental = 1.1F}, seed);
    assert(ms != -2);
    early += ms >= 100 && ms <= 200;
  }
  std::cout << early << " of 20 quiet vowels noticed within 200 ms\n";
  assert(early >= 7);
  // A missing follow-up may be a network failure. One inconclusive stop
  // must not disable detection of a nearby voice between syllables.
  unsigned recovered = 0, prompt = 0;
  for (unsigned seed = 1; seed <= 24; ++seed) {
    TalkOver ear;
    ear.expect(500);
    assert(run(ear, {}, seed + 20) == -1);
    ear.doubt();
    assert(ear.enough() == TalkOver::Settings{}.enough + 8);
    const int ms = run(ear, {.user = 0.25F}, seed);
    assert(ms != -2);
    recovered += ms >= 0;
    prompt += ms >= 0 && ms <= 1200;
  }
  std::cout << recovered << " of 24 quiet voices after one doubt, " << prompt << " by 1.2 s\n";
  assert(recovered >= 22 && prompt >= 16);
  for (unsigned seed = 31; seed <= 40; ++seed) {
    TalkOver ear;
    ear.expect(500);
    ear.doubt();
    assert(run(ear, {.noise = 100}, seed) == -1);
    assert(run(ear, {.noise = 100, .louder = 1.2F}, seed + 10) == -1);
  }
  // Someone much farther away than the one who asked does not count.
  TalkOver near;
  assert(run(near, {}, 21) == -1);
  near.expect(6000);
  assert(run(near, {.user = 0.25F}, 1) == -1);
  // Before it knows the loudspeaker it decides nothing, and doubt makes it slower.
  TalkOver fresh;
  assert(run(fresh, {.user = 1, .from = 0.05F}, 3) != -2);
  TalkOver sure, unsure;
  for (int i = 0; i < 9; ++i) unsure.doubt();
  assert(unsure.enough() == sure.enough() + 24);
  const int quick = run(sure, {.user = 1}, 2), slow = run(unsure, {.user = 1}, 2);
  assert(quick >= 0 && (slow == -1 || slow > quick));
  unsure.trust();
  assert(unsure.enough() == sure.enough());
  // The place of the microphone's blocks, with interrupts that come late.
  EarAlign align;
  for (const uint32_t phase : {0U, 3U, 5000U, 9999U}) { // Microseconds.
    align.begin();
    for (uint32_t n = 4; !align.ready(); ++n) {
      const uint32_t time = 10'000 * (n + 3) + phase + (n % 4 == 0 ? 1700 : n % 3);
      align.note(n, time / 10'000, time % 10'000);
    }
    const auto wanted = 240 * (100 + 3) + phase * 24 / 1000;
    assert(align.end(100) + 1 >= wanted && align.end(100) <= wanted + 1);
  }
}
