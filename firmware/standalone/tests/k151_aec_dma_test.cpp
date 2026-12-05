// SPDX-License-Identifier: MIT
#include "k151_aec_dma.hpp"
#include "k151_aec_observation.hpp"
#include "k151_aec_timeline.hpp"
#include "k151_probe_tone.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <numeric>
#include <string_view>

using namespace stackchan::standalone;
namespace {
using Probe = K151AecStopProbe;
using PcmBlock = std::array<int16_t, Probe::kFramesPerBlock * Probe::kSlots>;
i2s_isr_callback_t capture = nullptr;
int64_t time_us = 0;
int64_t sampled_stop = -1;

int64_t read_stop() { return sampled_stop; }

void push(PcmBlock& buffer, size_t size) {
  i2s_event_data_t event{buffer.data(), size};
  time_us += 10'000;
  assert(capture && !capture(nullptr, &event, nullptr));
  if (size == sizeof(buffer))
    assert(std::ranges::all_of(buffer, [](auto sample) { return sample == 0; }));
}

void offer(size_t size = 1920) {
  PcmBlock buffer{};
  for (size_t i = 0; i < buffer.size(); i += 4) {
    buffer[i] = 32767; // Microphone decoy.
    buffer[i + 1] = 37;
    buffer[i + 2] = -123;
    buffer[i + 3] = 78;
  }
  push(buffer, size);
}

void check_aligned_cutoff() {
  Probe analyzer;
  K151AecTimeline timeline;
  offer(); // DMA before START is discarded.
  assert(begin_k151_aec_dma());
  constexpr uint32_t kInjectedCutoff = 1'128;
  for (uint32_t origin = 0; origin < 2'400; origin += Probe::kFramesPerBlock) {
    PcmBlock source{}, destination{};
    for (uint32_t i = 0; i < Probe::kFramesPerBlock; ++i) {
      source[i * Probe::kSlots] = 32767; // Decoy remains loud after STOP.
      const auto frame = origin + i;
      if (frame >= 720 && frame < kInjectedCutoff)
        source[i * Probe::kSlots + Probe::kReferenceSlot] = frame % 24 < 12 ? 800 : -800;
    }
    push(source, sizeof(source));
    uint32_t first{};
    int64_t eof{};
    assert(take_k151_aec_block(destination, first, eof) && first == origin);
    assert(timeline.accept(first, eof));
    if (first == 720) assert(analyzer.begin_tone(60'720));
    if (first == 960) {
      auto stop = timeline.stop_bracket(55'000);
      assert(stop && stop->before_us == 50'000 && stop->after_us == 60'000);
      assert(stop->first_frame == 960 && stop->end_frame == 1'200);
      assert(analyzer.mark_stop(stop->first_frame));
    }
    assert(analyzer.observe(first, destination));
  }
  auto cutoff = analyzer.cutoff();
  assert(cutoff && cutoff->first_possible_frame == 1'104 && cutoff->quiet_by_frame == 1'152);
  assert(!k151_aec_dma_faulted());
  end_k151_aec_dma();
}

void check_cutoff_with_late_stop_publication(std::string_view scenario) {
  K151AecObservation observation;
  assert(begin_k151_aec_dma());
  for (uint32_t origin = 0; origin < 2'640; origin += Probe::kFramesPerBlock) {
    PcmBlock source{};
    for (uint32_t i = 0; i < Probe::kFramesPerBlock; ++i) {
      const auto frame = origin + i;
      if (scenario != "missing_tone" && frame >= 720 &&
          (frame < 1'128 || scenario == "not_quiet"))
        source[i * Probe::kSlots + Probe::kReferenceSlot] = frame % 24 < 12 ? 800 : -800;
      if (scenario == "dc_after_stop" && frame >= 1'128)
        source[i * Probe::kSlots + Probe::kReferenceSlot] = 1;
    }
    push(source, sizeof(source));
    if (origin < 720) {
      assert(!observation.pump_baseline());
      if (origin == 480) assert(!observation.begin_tone(60'720));
    } else if (origin <= 960) {
      assert(!observation.pump_playback(read_stop));
    } else {
      const auto* failed = observation.pump_after_stop(sampled_stop);
      if (scenario == "missing_tone") {
        assert(failed && std::string_view(failed) == "reference_tone_missing");
        end_k151_aec_dma();
        return;
      }
      assert(!failed);
      if (origin == 1'200)
        assert(std::string_view(observation.incomplete_reason()) == "post_stop_window_incomplete");
    }
    if (origin == 960) {
      // EOF has arrived before the playback task sees the STOP timestamp.
      assert(observation.frames() == 960);
      sampled_stop = 48'000;
    }
  }
  const auto result = observation.result(sampled_stop);
  const auto& post = observation.post_stop_levels();
  assert(post.windows == 60 && post.quiet_limit == 4);
  if (scenario == "dc_after_stop") {
    assert(post.quiet_windows == 0 && post.longest_quiet_run == 0 && post.last_tone_end_ms == 0);
    assert(post.total_energy == 1'440 && post.dc_energy == 1'440 && post.tone_energy == 0);
  } else if (scenario == "not_quiet") {
    assert(post.quiet_windows == 0 && post.longest_quiet_run == 0 && post.last_tone_end_ms == 60);
    assert(post.total_energy == 921'600'000 && post.dc_energy == 0 && post.tone_energy > 0);
  } else {
    assert(post.quiet_windows == 60 && post.longest_quiet_run == 60 && post.last_tone_end_ms == 0);
    assert(post.total_energy == 0 && post.dc_energy == 0 && post.tone_energy == 0);
  }
  if (scenario == "not_quiet" || scenario == "dc_after_stop") {
    assert(!result &&
           std::string_view(observation.incomplete_reason()) == "reference_quiet_unverified");
  } else {
    assert(result && result->bracket.first_frame == 960 && result->bracket.end_frame == 1'200);
    assert(result->cutoff.first_possible_frame == 1'104 && result->cutoff.quiet_by_frame == 1'152);
  }
  end_k151_aec_dma();
}

constexpr uint32_t kWindowSamples = Probe::kSampleRate / 1000;
constexpr uint32_t kStopBlock = 960;
constexpr uint32_t kPostStart = kStopBlock + Probe::kFramesPerBlock;
using Tail = std::array<std::array<int16_t, kWindowSamples>, 120>;
enum class TailPattern { dc_after_tone, nine_quiet, ten_quiet, sustained_tone };

Tail make_tail(TailPattern pattern) {
  constexpr auto tone = k151_probe_tone<Probe::kFramesPerBlock * 3>();
  Tail tail{};
  unsigned transients = 0;
  for (size_t ms = 0; ms < tail.size(); ++ms) {
    auto& window = tail[ms];
    // Approximate the recorded DC and 1 kHz energies with integer-mean signals.
    const int16_t dc = ms < 37 ? 14 : 13;
    window.fill(dc);
    if (ms < 2 || pattern == TailPattern::sustained_tone) {
      for (size_t i = 0; i < window.size(); ++i)
        window[i] += tone[Probe::kFramesPerBlock + i] / 156;
      continue;
    }
    if (pattern == TailPattern::dc_after_tone) continue;
    // Move the final two transients by 1 ms to switch between 9 and 10 ms suffixes.
    const size_t last_transient = pattern == TailPattern::ten_quiet ? 109 : 110;
    const bool transient = ms < 108 ? ms % 10 == 9
                                    : ms == last_transient - 1 || ms == last_transient;
    if (transient) {
      const int16_t pulse = transients++ < 8 ? 18 : 17;
      window[0] += pulse;
      window[1] -= pulse;
    }
  }
  return tail;
}

struct Replay {
  Probe::PostStopLevels levels;
  std::optional<Probe::Cutoff> timing;
};

Replay replay_tail(const Tail& tail, bool separate_dc) {
  // The real DMA port is one-shot. Give each comparison its own analyzer
  // and EOF timeline, just as in a fresh acquisition.
  Probe analyzer;
  K151AecTimeline timeline;
  int64_t eof_us = 0;
  for (uint32_t first = 0; first < kPostStart + tail.size() * kWindowSamples;
       first += Probe::kFramesPerBlock) {
    PcmBlock pcm{};
    if (first >= kPostStart) {
      const auto offset = (first - kPostStart) / kWindowSamples;
      for (size_t j = 0; j < Probe::kFramesPerBlock / kWindowSamples; ++j) {
        const auto& window = tail[offset + j];
        const int sum = std::accumulate(window.begin(), window.end(), 0);
        if (separate_dc) assert(sum % static_cast<int>(kWindowSamples) == 0);
        const int dc = separate_dc ? sum / static_cast<int>(kWindowSamples) : 0;
        for (size_t i = 0; i < window.size(); ++i)
          pcm[(j * kWindowSamples + i) * Probe::kSlots + Probe::kReferenceSlot] = window[i] - dc;
      }
    } else if (first >= Probe::kBaselineFrames) {
      for (size_t i = 0; i < Probe::kFramesPerBlock; ++i)
        pcm[i * Probe::kSlots + Probe::kReferenceSlot] = i % kWindowSamples < 12 ? 800 : -800;
    }
    eof_us += 10'000;
    assert(timeline.accept(first, eof_us));
    if (first == Probe::kBaselineFrames) assert(analyzer.begin_tone(60'720));
    if (first == kStopBlock) {
      const auto bracket = timeline.stop_bracket(48'000);
      assert(bracket && bracket->first_frame == kStopBlock && bracket->end_frame == kPostStart);
      assert(analyzer.mark_stop(bracket->first_frame));
    }
    assert(analyzer.observe(first, pcm));
    assert(std::ranges::all_of(pcm, [](auto sample) { return sample == 0; }));
  }
  const Replay replay{analyzer.post_stop_levels(), analyzer.cutoff()};
  assert(analyzer.reference_levels().baseline_energy_max == 0);
  assert(replay.levels.windows == tail.size() && replay.levels.quiet_limit == 4);
  assert(analyzer.fault() == Probe::Fault::none);
  return replay;
}

void check_dc_separation() {
  const auto dc_tail = make_tail(TailPattern::dc_after_tone);
  const auto raw = replay_tail(dc_tail, false);
  const auto centered = replay_tail(dc_tail, true);
  assert(raw.levels.quiet_windows == 0 && raw.levels.last_tone_end_ms == 2 && !raw.timing);
  assert(centered.levels.dc_energy == 0 && centered.levels.longest_quiet_run == 118 &&
         centered.levels.tone_energy == raw.levels.tone_energy);
  assert(centered.timing && centered.timing->stop_frame == kStopBlock);
  assert(centered.timing->first_possible_frame == kPostStart + kWindowSamples &&
         centered.timing->quiet_by_frame == kPostStart + 3 * kWindowSamples);
  assert(raw.levels.centered.first_frame == kPostStart &&
         raw.levels.centered.quiet_windows == 118 &&
         raw.levels.centered.longest_quiet_run == 118 &&
         raw.levels.centered.trailing_quiet_run == 118 &&
         raw.levels.centered.last_tone_end_ms == 2);

  // The raw summaries match, including the last coherent tone. Their order
  // alone decides whether the unchanged detector can confirm quiet.
  for (auto pattern : {TailPattern::nine_quiet, TailPattern::ten_quiet}) {
    const auto tail = make_tail(pattern);
    const auto unfiltered = replay_tail(tail, false);
    assert(!unfiltered.timing && unfiltered.levels.quiet_windows == 0);
    assert(unfiltered.levels.total_energy == 534'000 && unfiltered.levels.dc_energy == 510'696 &&
           unfiltered.levels.tone_energy == 15'770 && unfiltered.levels.last_tone_end_ms == 2);
    const auto ac = replay_tail(tail, true);
    assert(ac.levels.dc_energy == 0 && ac.levels.quiet_windows == 106 &&
           ac.levels.total_energy == unfiltered.levels.total_energy - unfiltered.levels.dc_energy &&
           ac.levels.tone_energy == unfiltered.levels.tone_energy);
    const auto& measured = unfiltered.levels.centered;
    assert(measured.first_frame == kPostStart && measured.quiet_windows == ac.levels.quiet_windows &&
           measured.longest_quiet_run == ac.levels.longest_quiet_run &&
           measured.trailing_quiet_run == ac.levels.longest_quiet_run &&
           measured.last_tone_end_ms == ac.levels.last_tone_end_ms);
    if (pattern == TailPattern::nine_quiet) {
      assert(ac.levels.longest_quiet_run == 9 && !ac.timing);
    } else {
      assert(ac.levels.longest_quiet_run == 10 && ac.timing);
      assert(ac.timing->first_possible_frame == kPostStart + kWindowSamples &&
             ac.timing->quiet_by_frame == kPostStart + 111 * kWindowSamples);
    }
  }

  const auto still_playing = replay_tail(make_tail(TailPattern::sustained_tone), true);
  assert(!still_playing.timing && still_playing.levels.dc_energy == 0 &&
         still_playing.levels.quiet_windows == 0 && still_playing.levels.last_tone_end_ms == 120);
  assert(still_playing.levels.centered.quiet_windows == 0 &&
         still_playing.levels.centered.last_tone_end_ms == 120);

  auto fractional = dc_tail;
  for (size_t ms = 2; ms < fractional.size(); ++ms)
    for (size_t i = 0; i < 5; ++i) ++fractional[ms][i];
  // For five unit increments AC energy is 95/24, just below the unchanged limit.
  auto measured = replay_tail(fractional, false).levels;
  assert(measured.quiet_windows == 0 && measured.centered.trailing_quiet_run == 118);
  for (size_t ms = 2; ms < fractional.size(); ++ms) ++fractional[ms][5];
  // The sixth increment raises AC energy to 4.5.
  measured = replay_tail(fractional, false).levels;
  assert(measured.quiet_windows == 0 && measured.centered.trailing_quiet_run == 0);
}

void check_bad_baseline(std::string_view scenario) {
  K151AecObservation observation;
  assert(begin_k151_aec_dma());
  PcmBlock source{};
  push(source, sizeof(source));
  assert(!observation.pump_baseline());
  if (scenario == "clock_gap") time_us += 4'000;
  if (scenario == "clipping") source[Probe::kReferenceSlot] = 32767;
  push(source, scenario == "bad_descriptor" ? 8 : sizeof(source));
  const auto* failed = observation.pump_baseline();
  assert(failed);
  const auto expected = scenario == "clock_gap" ? "rx_timeline" :
      scenario == "clipping" ? "reference_clipped" : "rx_dma";
  assert(std::string_view(failed) == expected);
  end_k151_aec_dma();
}
}

extern "C" int64_t esp_timer_get_time() { return time_us; }
extern "C" esp_err_t i2s_channel_register_event_callback(
    i2s_chan_handle_t, const i2s_event_callbacks_t* callbacks, void*) {
  assert(!callbacks->on_sent);
  capture = callbacks->on_recv;
  return ESP_OK;
}

int main(int argc, char** argv) {
  assert(attach_k151_aec_dma(nullptr)); // Host stub supplies the callback.
  const std::string_view scenario = argc > 1 ? argv[1] : "";
  if (scenario == "dc_separation") {
    check_dc_separation();
    return 0;
  }
  if (scenario == "late_stop" || scenario == "missing_tone" || scenario == "not_quiet" ||
      scenario == "dc_after_stop") {
    check_cutoff_with_late_stop_publication(scenario);
    return 0;
  }
  if (scenario == "clock_gap" || scenario == "clipping" || scenario == "bad_descriptor") {
    check_bad_baseline(scenario);
    return 0;
  }
  if (scenario == "cutoff") {
    check_aligned_cutoff();
    return 0;
  }
  offer(); // No collection before enable.
  std::array<int16_t, 960> copy{};
  uint32_t first{};
  int64_t eof{};
  assert(!take_k151_aec_block(copy, first, eof));
  assert(begin_k151_aec_dma());
  offer();
  assert(take_k151_aec_block(copy, first, eof) && first == 0 && eof == 20'000);
  for (size_t i = 0; i < copy.size(); ++i) assert(copy[i] == (i % 4 == 1 ? 37 : 0));
  assert(!take_k151_aec_block(copy, first, eof));
  assert(std::ranges::all_of(copy, [](auto sample) { return sample == 0; }));
  if (argc == 1) {
    for (unsigned i = 0; i < 17; ++i) offer();
  } else {
    offer(8); // Short descriptor is invalid, not a quiet event.
  }
  assert(k151_aec_dma_faulted() && !take_k151_aec_block(copy, first, eof));
  end_k151_aec_dma();
  offer();
  assert(!begin_k151_aec_dma());
  assert(!take_k151_aec_block(copy, first, eof));
}
