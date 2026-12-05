// SPDX-License-Identifier: MIT
#include "k151_aec_stop_probe.hpp"
#include "k151_aec_timeline.hpp"
#include "k151_aec_spectrum.hpp"
#include <cmath>
#include "k151_probe_tone.hpp"

#include <algorithm>
#include <array>
#include <cassert>

using namespace stackchan::standalone;

namespace {
using Probe = K151AecStopProbe;
constexpr auto tone = k151_probe_tone<Probe::kFramesPerBlock * 3>();
enum class Signal { quiet, tone, weak_tone, mic_only, clipped, wrong_frequency,
                    biased_tone, biased_weak_tone, dc, single_pulse, two_equal_pulses };

bool feed(Probe& probe, uint32_t first, Signal signal, size_t tone_frames = Probe::kFramesPerBlock) {
  std::array<int16_t, Probe::kFramesPerBlock * Probe::kSlots> dma{};
  for (size_t frame = 0; frame < Probe::kFramesPerBlock; ++frame) {
    const int16_t value = tone[Probe::kFramesPerBlock + (frame + 5) % 24] / 8;
    dma[frame * Probe::kSlots] = value; // Always make the microphone a false witness.
    auto& reference = dma[frame * Probe::kSlots + Probe::kReferenceSlot];
    reference = frame % 2 ? 3 : -3;
    if (signal == Signal::tone && frame < tone_frames) reference = value;
    if (signal == Signal::weak_tone) reference = value / 64;
    if (signal == Signal::wrong_frequency) reference = frame % 2 ? 512 : -512;
    if (signal == Signal::biased_tone) reference = value - 600;
    if (signal == Signal::biased_weak_tone) reference = value / 64 + 600;
    if (signal == Signal::dc) reference = 32766;
    if (signal == Signal::single_pulse) reference = frame % 24 ? 31000 : -31000;
    if (signal == Signal::two_equal_pulses)
      reference = frame % 24 == 0 ? 15000 : frame % 24 == 12 ? -15000 : 0;
    if (signal == Signal::clipped) reference = 32767;
    dma[frame * Probe::kSlots + 2] = value;
  }
  const bool accepted = probe.observe(first, dma);
  assert(std::ranges::all_of(dma, [](auto sample) { return sample == 0; }));
  return accepted;
}

void establish_baseline(Probe& probe, uint32_t planned_end = 60'720) {
  for (uint32_t first = 0; first < 720; first += 240)
    assert(feed(probe, first, Signal::quiet));
  assert(probe.begin_tone(planned_end));
}

void establish_tone(Probe& probe) {
  establish_baseline(probe);
  assert(feed(probe, 720, Signal::tone));
}

void test_phase_continuity_uses_only_complete_playback_blocks() {
  Probe steady, reversed;
  establish_baseline(steady);
  establish_baseline(reversed);
  assert(steady.reference_levels().phase_continuity.blocks == 0);
  std::array<int16_t, Probe::kFramesPerBlock * Probe::kSlots> block{};
  for (auto* probe : {&steady, &reversed}) {
    for (size_t i = 0; i < Probe::kFramesPerBlock; ++i) {
      const auto value = tone[Probe::kFramesPerBlock + (i + 5) % 24];
      const bool reverse = probe == &reversed && (i / Probe::kSpectrumFrames) % 2;
      block[i * Probe::kSlots + Probe::kReferenceSlot] =
          static_cast<int16_t>(reverse ? -value : value);
    }
    assert(probe->observe(720, block));
    assert(std::ranges::all_of(block, [](auto value) { return value == 0; }));
    assert(probe->reference_levels().longest_tone_run == 10);
    assert(probe->reference_levels().phase_continuity.blocks == 1);
  }
  const auto& a = steady.reference_levels().phase_continuity;
  const auto& b = reversed.reference_levels().phase_continuity;
  assert(a.window_sum_sq > 0 && a.window_sum_sq == b.window_sum_sq);
  assert(a.vector_sum_sq == 10 * a.window_sum_sq);
  assert(b.vector_sum_sq * 25 == a.vector_sum_sq);

  assert(steady.mark_stop(960));
  assert(feed(steady, 960, Signal::quiet));
  assert(a.blocks == 1);

  assert(!feed(reversed, 960, Signal::clipped));
  assert(b.blocks == 1);
  Probe quiet;
  establish_baseline(quiet);
  assert(feed(quiet, 720, Signal::mic_only));
  const auto& q = quiet.reference_levels().phase_continuity;
  assert(q.blocks == 1 && q.window_sum_sq == 0 && q.vector_sum_sq == 0);
}

void test_failure_spectrum() {
  using Block = std::array<int16_t, Probe::kFramesPerBlock * Probe::kSlots>;
  constexpr double kTwoPi = 6.283185307179586;
  const auto sine = [](unsigned hz, unsigned frame) {
    return std::sin(kTwoPi * hz * frame / Probe::kSampleRate);
  };
  const auto feed_and_measure = [](Probe& probe, K151AecSpectrum& spectrum, Block& block) {
    const bool accepted = probe.observe(960, block, [&](auto pcm, uint16_t failed_windows) {
      spectrum.observe(pcm, failed_windows);
    });
    assert(std::ranges::all_of(block, [](int16_t sample) { return sample == 0; }));
    return accepted;
  };
  for (auto frequency : {500u, 2000u, 3000u, 11000u, 12000u, 0u}) {
    Probe probe;
    establish_baseline(probe);
    assert(feed(probe, 720, Signal::quiet));
    K151AecSpectrum spectrum;
    Block block{};
    for (unsigned frame = 0; frame < Probe::kFramesPerBlock; ++frame) {
      auto sample = frequency ? 350 * sine(frequency, frame) : 0.0;
      if (frequency == 12000) sample = frame % 2 ? -350 : 350;
      if (!frequency)
        for (unsigned mixed : {3000u, 4500u, 5500u, 6500u, 8000u, 9500u})
          sample += 90 * sine(mixed, frame);
      block[frame * Probe::kSlots + Probe::kReferenceSlot] = static_cast<int16_t>(sample);
    }
    assert(feed_and_measure(probe, spectrum, block));
    const auto& result = spectrum.failure_summary();
    assert(result.windows == 5 && result.failed_windows == 10 && result.ac_energy > 0);
    if (frequency == 500 || frequency == 2000) {
      const auto band = frequency == 500 ? 0 : 2;
      assert(result.band_energy[band] * 100 >= result.ac_energy * 98);
    } else {
      const auto& e = result.band_energy;
      assert((e[0] + e[1] + e[2]) * 100 <= result.ac_energy);
    }
    uint64_t attributed = 0;
    for (const auto energy : result.band_energy) attributed += energy;
    for (const auto energy : result.residual_energy) attributed += energy;
    assert(attributed <= result.ac_energy);
    if (frequency >= 3000) {
      const auto bin = std::ranges::find(K151AecSpectrum::kResidualBins, frequency / 500);
      assert(bin != K151AecSpectrum::kResidualBins.end());
      const auto index = bin - K151AecSpectrum::kResidualBins.begin();
      assert(result.residual_energy[index] * 100 >= result.ac_energy * 98);
    }
  }

  Probe alternating;
  establish_baseline(alternating);
  assert(feed(alternating, 720, Signal::quiet));
  K151AecSpectrum paired_spectrum;
  Block mixed{};
  for (unsigned frame = 0; frame < Probe::kFramesPerBlock; ++frame) {
    // Two full 1 ms failures in one pair and a single failure in the next.
    const bool interferes = frame >= 48 && frame < 120;
    const auto sample = frame < 144 ? 350 * sine(interferes ? 2000 : 1000, frame) : 0;
    mixed[frame * Probe::kSlots + Probe::kReferenceSlot] = static_cast<int16_t>(sample);
  }
  assert(feed_and_measure(alternating, paired_spectrum, mixed));
  assert(alternating.reference_levels().coherence_failures.windows == 3);
  assert(paired_spectrum.summary().windows == 5);
  assert(paired_spectrum.failure_summary().windows == 2);
  assert(paired_spectrum.failure_summary().failed_windows == 3);

  Probe terminal;
  establish_tone(terminal);
  K151AecSpectrum terminal_spectrum;
  Block lost{};
  for (unsigned frame = 0; frame < Probe::kFramesPerBlock; ++frame)
    lost[frame * Probe::kSlots + Probe::kReferenceSlot] = 310;
  assert(!feed_and_measure(terminal, terminal_spectrum, lost));
  assert(terminal.fault() == Probe::Fault::tone_lost);
  assert(terminal.reference_levels().coherence_failures.windows == 1);
  assert(terminal_spectrum.failure_summary().windows == 0);

  Probe clipped;
  establish_baseline(clipped);
  assert(feed(clipped, 720, Signal::quiet));
  K151AecSpectrum clipped_spectrum;
  Block partial_pair{};
  for (unsigned frame = 0; frame < 24; ++frame)
    partial_pair[frame * Probe::kSlots + Probe::kReferenceSlot] = 310;
  partial_pair[24 * Probe::kSlots + Probe::kReferenceSlot] = INT16_MAX;
  assert(!feed_and_measure(clipped, clipped_spectrum, partial_pair));
  assert(clipped.fault() == Probe::Fault::clipping);
  assert(clipped.reference_levels().coherence_failures.windows == 1);
  assert(clipped_spectrum.failure_summary().windows == 0);
}
}

int main() {
  test_phase_continuity_uses_only_complete_playback_blocks();
  test_failure_spectrum();
  for (const auto frequency : {500, 1000, 2000}) {
    K151AecSpectrum spectrum;
    std::array<int16_t, Probe::kFramesPerBlock * Probe::kSlots> pcm{};
    for (unsigned frame = 0; frame < Probe::kFramesPerBlock; ++frame) {
      const auto phase = 2 * std::acos(-1.0) * frame / Probe::kSampleRate;
      pcm[frame * Probe::kSlots] = 20000; // The microphone slot is ignored.
      pcm[frame * Probe::kSlots + Probe::kReferenceSlot] =
          static_cast<int16_t>(200 * std::sin(frequency * phase + 0.43));
    }
    spectrum.observe(pcm);
    const auto measured = spectrum.summary();
    assert(measured.windows == 5 && measured.max_energy > 930000);
    assert(std::ranges::all_of(measured.failure_spectrum.residual_energy, [](auto n) { return n == 0; }));
    for (unsigned i = 0; i < measured.peak_energy.size(); ++i) {
      if ((500u << i) == static_cast<unsigned>(frequency))
        assert(measured.peak_energy[i] > 900000 &&
               measured.peak_energy[i] <= measured.max_energy);
      else
        assert(measured.peak_energy[i] < 20);
    }
    pcm.fill(INT16_MAX);
    spectrum.observe(pcm);
    assert(spectrum.summary().windows == measured.windows);
  }

  K151AecTimeline clock;
  assert(clock.accept(0, 10'000));
  assert(!clock.stop_bracket(10'000)); // A previous and next EOF are both required.
  assert(clock.accept(240, 19'900));
  const auto bracket = clock.stop_bracket(14'300);
  assert(bracket && bracket->first_frame == 240 && bracket->end_frame == 480);
  assert(bracket->before_us == 10'000 && bracket->after_us == 19'900);
  assert(!clock.stop_bracket(19'900) && !clock.stop_bracket(9'999));
  assert(!clock.accept(480, 39'900) && !clock.valid()); // A missing EOF cannot become quiet.
  assert(!clock.stop_bracket(14'300));
  K151AecTimeline rollback;
  assert(rollback.accept(0, 30'000) && !rollback.accept(240, 29'999));
  K151AecTimeline skipped;
  assert(skipped.accept(0, 30'000) && !skipped.accept(480, 40'000));

  static_assert(Probe::kSampleRate == 24000 && Probe::kReferenceSlot == 1 && Probe::kSlots == 4);
  static_assert(Probe::kBclkHz == 1536000);
  for (auto signal : {Signal::tone, Signal::weak_tone, Signal::wrong_frequency, Signal::mic_only}) {
    Probe levels;
    establish_baseline(levels);
    assert(!levels.reference_levels().playback_windows);
    assert(feed(levels, 720, signal) && feed(levels, 960, signal));
    const auto& observed = levels.reference_levels();
    assert(observed.playback_windows == 20 && observed.baseline_energy_max == 216);
    assert(observed.tone_energy_max <= observed.playback_energy_max);
    if (signal == Signal::tone) {
      assert(observed.energy_pass_windows == 20 && observed.coherent_windows == 20);
      assert(observed.longest_tone_run == 20);
    } else {
      assert(observed.longest_tone_run == 0);
      assert(observed.coherent_windows == (signal == Signal::weak_tone ? 20u : 0u));
      assert(observed.energy_pass_windows == (signal == Signal::wrong_frequency ? 20u : 0u));
    }
  }

  for (auto signal : {Signal::biased_tone, Signal::biased_weak_tone,
                      Signal::wrong_frequency, Signal::dc}) {
    Probe probe;
    establish_baseline(probe);
    assert(probe.reference_levels().coherence_failures.windows == 0);
    assert(feed(probe, 720, signal));
    const auto& levels = probe.reference_levels();
    const auto& failures = levels.coherence_failures;
    assert(levels.energy_pass_windows == 10 && levels.coherent_windows == 0);
    assert(failures.windows == 10 && failures.total_energy == 10 * levels.playback_energy_max);
    assert(failures.centered_pass_windows == (signal == Signal::biased_tone ? 10u : 0u));
    assert(failures.dominant_sample_windows == 0);
    assert(failures.dc_energy + failures.residual_energy <= failures.total_energy);
    if (signal == Signal::wrong_frequency) {
      assert(failures.dc_energy == 0 && failures.residual_energy == failures.total_energy);
    } else if (signal == Signal::dc) {
      assert(failures.dc_energy == failures.total_energy && failures.residual_energy == 0);
    } else {
      assert(failures.dc_energy == 10u * 24 * 600 * 600);
    }
    assert(!probe.mark_stop(960) && probe.fault() == Probe::Fault::tone_missing);
  }

  for (auto signal : {Signal::single_pulse, Signal::two_equal_pulses}) {
    Probe probe;
    establish_baseline(probe);
    assert(feed(probe, 720, signal));
    const auto& levels = probe.reference_levels();
    assert(levels.longest_tone_run == 0);
    assert(levels.coherence_failures.windows == 10);
    // Two equal, opposite samples each account for exactly half the AC energy.
    assert(levels.coherence_failures.dominant_sample_windows == 10);
  }

  Probe good;
  establish_tone(good);
  assert(good.mark_stop(960 + 29));
  assert(feed(good, 960, Signal::tone, 73));
  assert(!good.cutoff()); // A short dip cannot finish the observation.
  for (uint32_t first = 1200; first <= 2160; first += 240)
    assert(feed(good, first, Signal::quiet));
  const auto cut = good.cutoff();
  assert(cut && cut->stop_frame == 989);
  assert(cut->first_possible_frame <= 1033 && cut->quiet_by_frame >= 1033);
  assert(cut->quiet_by_frame - cut->first_possible_frame <= 72);
  assert(good.reference_levels().coherence_failures.windows == 0);

  for (auto signal : {Signal::mic_only, Signal::wrong_frequency}) {
    Probe no_reference;
    establish_baseline(no_reference);
    assert(feed(no_reference, 720, signal));
    assert(!no_reference.mark_stop(960));
    assert(!no_reference.cutoff());
  }

  Probe silence_before_stop;
  establish_tone(silence_before_stop);
  assert(silence_before_stop.mark_stop(960 + 48));
  assert(!feed(silence_before_stop, 960, Signal::quiet));
  assert(!silence_before_stop.cutoff());

  Probe no_stop;
  establish_tone(no_stop);
  assert(!feed(no_stop, 960, Signal::quiet));
  assert(!no_stop.cutoff());

  Probe missing_dma;
  establish_tone(missing_dma);
  assert(missing_dma.mark_stop(960));
  assert(!feed(missing_dma, 1200, Signal::quiet));
  assert(!missing_dma.cutoff());
  assert(!feed(missing_dma, 960, Signal::quiet));

  Probe unknown_stop_frame;
  establish_tone(unknown_stop_frame);
  assert(!unknown_stop_frame.mark_stop(1200));
  assert(!unknown_stop_frame.cutoff());

  Probe natural_end;
  establish_baseline(natural_end, 2'160);
  assert(feed(natural_end, 720, Signal::tone));
  assert(!natural_end.mark_stop(961)); // The 50 ms witness would overlap the planned end.
  assert(!natural_end.cutoff());

  Probe clipped;
  establish_baseline(clipped);
  assert(!feed(clipped, 720, Signal::clipped));
  assert(!clipped.cutoff());
  assert(clipped.reference_levels().coherence_failures.windows == 0);

  Probe rebound;
  establish_tone(rebound);
  assert(rebound.mark_stop(960));
  assert(feed(rebound, 960, Signal::quiet));
  assert(feed(rebound, 1200, Signal::tone));
  for (uint32_t first = 1440; first < 2160; first += 240)
    assert(feed(rebound, first, Signal::quiet));
  const auto late_cut = rebound.cutoff();
  assert(late_cut && late_cut->first_possible_frame >= 1416 && late_cut->quiet_by_frame == 1464);

  Probe malformed;
  std::array<int16_t, 7> short_read{};
  short_read.fill(123);
  assert(!malformed.observe(0, short_read));
  assert(std::ranges::all_of(short_read, [](auto sample) { return sample == 0; }));
  assert(!malformed.begin_tone(60'720));
}
