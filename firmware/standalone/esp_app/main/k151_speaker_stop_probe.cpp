// SPDX-License-Identifier: MIT
#include "k151_audio_hold_hooks.hpp"
#include "k151_board_bus.hpp"
#include "k151_display_stop.hpp"
#include "k151_lcd_panel.hpp"
#include "k151_probe_tone.hpp"
#include "k151_speaker_stop_probe.hpp"
#include "k151_speaker_stop_timing.hpp"
#ifdef STACKCHAN_K151_AEC_REFERENCE_PROBE
#include "k151_aec_observation.hpp"
#endif
#include <cstdio>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace stackchan::standalone {
namespace {
constexpr auto tone = k151_probe_tone<6000>();
constexpr int kRepetitions = 10; // At most 2.5 seconds at 24 kHz.
#ifdef STACKCHAN_K151_AEC_REFERENCE_PROBE
using Aec = K151AecStopProbe;
constexpr unsigned kAecToneBlocks = tone.size() * kRepetitions / Aec::kFramesPerBlock;
constexpr auto kAecPlannedEnd = Aec::kBaselineFrames + kAecToneBlocks * Aec::kFramesPerBlock;
#endif
struct StopDiagnostic {
  bool screen_stop_sampled = false;
  bool pcm_write_rejected = false;
  K151SpeakerCleanupStage cleanup_stage = K151SpeakerCleanupStage::none;
  bool reset_latch_verified = false;
  bool tx_idle_observed = false;
  std::optional<uint32_t> reset_idle_us{};
};
struct Report {
  const char* result;
  std::optional<uint32_t> sampled_us{};
  unsigned pcm_blocks = 0;
  bool dma_complete = false;
  bool standby_confirmed = false;
  StopDiagnostic stop{};
#ifdef STACKCHAN_K151_AEC_REFERENCE_PROBE
  std::optional<K151AecStopResult> aec{};
  const char* failure_stage = nullptr;
  const char* reference_failure = nullptr;
  Aec::ReferenceLevels reference_levels{};
  Aec::PostStopLevels post_stop_levels{};
  K151AecSpectrum::Summary spectrum{};
  std::optional<std::array<uint8_t, 2>> adc_clock{};
  std::optional<uint16_t> aw88298_i2sctrl{};
  std::optional<K151AecStopSource> stop_source{};
#ifdef STACKCHAN_K151_AEC_REFERENCE_GAIN_24DB
  std::optional<uint8_t> reference_gain{};
#endif
#endif
};

Report preparation_failure([[maybe_unused]] const char* stage) {
  Report report{"preparation_failed"};
#ifdef STACKCHAN_K151_AEC_REFERENCE_PROBE
  report.failure_stage = stage;
#endif
  return report;
}

#ifdef STACKCHAN_K151_AEC_REFERENCE_PROBE
void format_aec_pair(char (&text)[10], const std::optional<std::array<uint8_t, 2>>& pair) {
  if (pair)
    std::snprintf(text, sizeof(text), "[%u,%u]", unsigned((*pair)[0]), unsigned((*pair)[1]));
}

void print_aec_residual_spectrum(const K151AecSpectrum::FailureSummary& summary) {
  constexpr auto prefix = "{\"aec_residual_spectrum\":\"K151_AEC_REFERENCE_STOP_V1\","
                          "\"residual_spectrum\":";
  if (!summary.windows) {
    std::printf("%snull}\n", prefix);
    return;
  }
  // Playback limits each sum to 14 decimal digits. Allow space for uint64_t
  // values as well so formatting stays bounded if those limits change.
  char bins[K151AecSpectrum::kResidualBins.size() * 21 + 2];
  size_t used = 1;
  bins[0] = '[';
  for (size_t i = 0; i < summary.residual_energy.size(); ++i) {
    const auto written = std::snprintf(bins + used, sizeof(bins) - used, "%s%llu", i ? "," : "",
                                       static_cast<unsigned long long>(summary.residual_energy[i]));
    if (written < 0 || static_cast<size_t>(written) >= sizeof(bins) - used - 1) return;
    used += static_cast<size_t>(written);
  }
  bins[used] = ']';
  bins[used + 1] = '\0';
  std::printf("%s%s}\n", prefix, bins);
}

void print_aec_observations(const Report& report) {
  char clock[10] = "null", bands[128] = "null", stop[128] = "null", failed[176] = "null";
  format_aec_pair(clock, report.adc_clock);
  const auto& spectrum = report.spectrum;
  if (spectrum.windows)
    std::snprintf(bands, sizeof(bands),
                "{\"windows_2ms\":%u,\"max_energy\":%llu,\"peak_energy\":[%llu,%llu,%llu]}",
                unsigned(spectrum.windows), static_cast<unsigned long long>(spectrum.max_energy),
                static_cast<unsigned long long>(spectrum.peak_energy[0]),
                static_cast<unsigned long long>(spectrum.peak_energy[1]),
                static_cast<unsigned long long>(spectrum.peak_energy[2]));
  if (const auto& source = report.stop_source) {
    char age[12] = "null", contacts[5] = "null", masks[10] = "null", inputs[10] = "null";
    if (source->sample_age_us)
      std::snprintf(age, sizeof(age), "%u", unsigned(*source->sample_age_us));
    if (source->contacts)
      std::snprintf(contacts, sizeof(contacts), "%u", unsigned(*source->contacts));
    format_aec_pair(masks, source->masks);
    format_aec_pair(inputs, source->inputs);
    std::snprintf(stop, sizeof(stop), "{\"gpio_low\":%s,\"sample_age_us\":%s,"
                  "\"contacts\":%s,\"masks\":%s,\"inputs\":%s}",
                  source->gpio_low ? "true" : "false", age, contacts, masks, inputs);
  }
  const auto& failures = report.reference_levels.coherence_failures;
  if (failures.windows)
    std::snprintf(failed, sizeof(failed),
                  "{\"windows\":%u,\"centered_pass_windows\":%u,\"dominant_sample_windows\":%u,"
                  "\"total_energy\":%llu,"
                  "\"dc_energy\":%llu,\"residual_energy\":%llu}",
                  unsigned(failures.windows), unsigned(failures.centered_pass_windows),
                  unsigned(failures.dominant_sample_windows),
                  static_cast<unsigned long long>(failures.total_energy),
                  static_cast<unsigned long long>(failures.dc_energy),
                  static_cast<unsigned long long>(failures.residual_energy));
#ifdef STACKCHAN_K151_AEC_REFERENCE_GAIN_24DB
  char gain[32] = ",\"reference_gain_reg45\":null";
  if (report.reference_gain)
    std::snprintf(gain, sizeof(gain), ",\"reference_gain_reg45\":%u", unsigned(*report.reference_gain));
#else
  constexpr auto gain = "";
#endif
  // The USB task can also emit a cue, so write this whole line in one call.
  std::printf("{\"aec_observations\":\"K151_AEC_REFERENCE_STOP_V1\",\"adc_clock\":%s,"
              "\"spectrum\":%s,\"stop_source\":%s,\"coherence_failures\":%s%s}\n",
              clock, bands, stop, failed, gain);
  const auto& related = spectrum.failure_spectrum;
  if (related.windows) {
    std::printf("{\"aec_failure_spectrum\":\"K151_AEC_REFERENCE_STOP_V1\","
                "\"failure_spectrum\":{\"windows_2ms\":%u,\"failed_windows_1ms\":%u,"
                "\"ac_energy\":%llu,\"band_energy\":[%llu,%llu,%llu]}}\n",
                unsigned(related.windows), unsigned(related.failed_windows),
                static_cast<unsigned long long>(related.ac_energy),
                static_cast<unsigned long long>(related.band_energy[0]),
                static_cast<unsigned long long>(related.band_energy[1]),
                static_cast<unsigned long long>(related.band_energy[2]));
  } else {
    std::puts("{\"aec_failure_spectrum\":\"K151_AEC_REFERENCE_STOP_V1\",\"failure_spectrum\":null}");
  }
  print_aec_residual_spectrum(related);
  char i2sctrl[6] = "null";
  if (report.aw88298_i2sctrl)
    std::snprintf(i2sctrl, sizeof(i2sctrl), "%u", unsigned(*report.aw88298_i2sctrl));
  std::printf("{\"aec_amp_format\":\"K151_AEC_REFERENCE_STOP_V1\",\"aw88298_i2sctrl\":%s}\n", i2sctrl);
  const auto& phase = report.reference_levels.phase_continuity;
  std::printf("{\"aec_phase_continuity\":\"K151_AEC_REFERENCE_STOP_V1\","
              "\"phase_continuity\":{\"blocks\":%u,\"vector_sum_sq\":%llu,\"window_sum_sq\":%llu}}\n",
              unsigned(phase.blocks), static_cast<unsigned long long>(phase.vector_sum_sq),
              static_cast<unsigned long long>(phase.window_sum_sq));
  const auto& post = report.post_stop_levels;
  const auto& centered = post.centered;
  if (post.windows)
    std::printf("{\"aec_post_stop_levels\":\"K151_AEC_REFERENCE_STOP_V1\","
                "\"post_stop_levels\":{\"windows\":%u,\"quiet_limit\":%llu,\"quiet_windows\":%u,"
                "\"longest_quiet_run\":%u,\"last_tone_end_ms\":%u,\"total_energy\":%llu,"
                "\"dc_energy\":%llu,\"tone_energy\":%llu,"
                "\"centered\":{\"first_frame\":%u,\"quiet_windows\":%u,\"longest_quiet_run\":%u,"
                "\"trailing_quiet_run\":%u,\"last_tone_end_ms\":%u}}}\n",
                unsigned(post.windows), static_cast<unsigned long long>(post.quiet_limit),
                unsigned(post.quiet_windows), unsigned(post.longest_quiet_run),
                unsigned(post.last_tone_end_ms), static_cast<unsigned long long>(post.total_energy),
                static_cast<unsigned long long>(post.dc_energy),
                static_cast<unsigned long long>(post.tone_energy), unsigned(centered.first_frame),
                unsigned(centered.quiet_windows), unsigned(centered.longest_quiet_run),
                unsigned(centered.trailing_quiet_run), unsigned(centered.last_tone_end_ms));
}
#endif
}

class K151SpeakerStopProbe final {
 public:
  Report run(const std::atomic_bool& owner, K151AudioBoardEvidence evidence, K151SpeakerStopCue& cue) {
    auto result = exercise(owner, evidence, cue);
    // Read before disarm, which latches STOP itself. Default shutdown also
    // holds reset, but only the earlier fallback in speaker_off is evidence here.
    result.stop.screen_stop_sampled = stop_.load() && K151DisplayStop::observed_at_us() >= 0;
    result.stop.reset_latch_verified = codec_.speaker_stop_reset_latch_verified();
    result.stop.tx_idle_observed |= codec_.speaker_stop_tx_idle();
    const bool codec_released = codec_.shutdown();
    result.stop.cleanup_stage = codec_.speaker_cleanup_stage();
#ifdef STACKCHAN_K151_AEC_REFERENCE_PROBE
    result.adc_clock = codec_.aec_clock_registers();
    result.aw88298_i2sctrl = codec_.aec_amp_format_register();
#ifdef STACKCHAN_K151_AEC_REFERENCE_GAIN_24DB
    result.reference_gain = codec_.aec_gain_register();
#endif
    if (result.stop.screen_stop_sampled && result.standby_confirmed && codec_released &&
        !codec_.cleanup_unverified())
      result.stop_source = K151DisplayStop::observe_aec_source(panel_);
#endif
    if (codec_.cleanup_unverified() || !release_panel() ||
        (result.standby_confirmed && !codec_released)) {
      result.result = "cleanup_failed";
      result.sampled_us.reset();
#ifdef STACKCHAN_K151_AEC_REFERENCE_PROBE
      result.standby_confirmed = false;
      result.aec.reset();
      result.post_stop_levels = {};
#endif
    }
    return result;
  }

 private:
  Report exercise(const std::atomic_bool& owner, K151AudioBoardEvidence evidence,
                  K151SpeakerStopCue& cue) {
    if (!owner.load() || !evidence.verified() || lv_is_initialized())
      return preparation_failure("board_admission");
    if (!k151::open_board_bus(bus_)) return preparation_failure("board_bus");
    lv_init();
    lvgl_owned_ = true;
    if (!panel_.start(bus_, true) || !owner.load()) return preparation_failure("panel_start");
    auto* label = lv_label_create(lv_display_get_screen_active(panel_.display()));
    if (!label) return preparation_failure("panel_label");
#ifdef STACKCHAN_K151_AEC_REFERENCE_PROBE
    lv_label_set_text(label, "Local audio test");
#else
    lv_label_set_text(label, "Wait for PC, then tap screen");
#endif
    lv_obj_center(label);
    if (!panel_.present_now() || !owner.load()) return preparation_failure("panel_present");

    const auto armed = K151DisplayStop::arm(bus_, panel_);
    stop_owned_ = armed != K151DisplayStop::ArmResult::unavailable;
    if (armed != K151DisplayStop::ArmResult::armed) return preparation_failure("stop_input");
    const auto settled_from = esp_timer_get_time();
    for (;;) {
      const auto now = esp_timer_get_time();
      if (!owner.load()) return {"host_stopped"};
      if (stop_.load()) return {"screen_stop_before_playing"};
      if (settled_from < 0 || now < settled_from) return {"clock_fault"};
      if (now - settled_from >= 150'000) break;
      vTaskDelay(1);
    }

    AudioGuard audio{k151_audio_hooks(codec_, owner, stop_, owner, evidence, bus_)};
    if (!audio.initialize(owner.load() && !stop_.load(), evidence.verified())) {
#ifdef STACKCHAN_K151_AEC_REFERENCE_PROBE
      return preparation_failure(codec_.aec_setup_stage());
#else
      return preparation_failure("audio_admission");
#endif
    }
    std::puts("{\"mic_trial\":\"SPEAKER_STOP_ARMED\",\"operating_admission\":false}");
    (void)std::fflush(stdout);
    if (!owner.load()) return {"host_stopped"};
    if (stop_.load()) return {"screen_stop_before_playing"};
#ifdef STACKCHAN_K151_AEC_REFERENCE_PROBE
    return play_aec(audio, owner, cue);
#else
    if (!audio.playback_begin()) return {"amplifier_start_failed"};
    return play(audio, owner, cue);
#endif
  }

#ifdef STACKCHAN_K151_AEC_REFERENCE_PROBE
  Report play_aec(AudioGuard& audio, const std::atomic_bool& owner, K151SpeakerStopCue& cue) {
    K151AecObservation observation;
    if (!codec_.start_aec_reference())
      return {.result = "reference_setup_failed", .failure_stage = codec_.aec_setup_stage()};
    const auto start = esp_timer_get_time();
    int64_t previous = start;
    enum class Window { open, expired, clock_fault };
    const auto window = [&](int64_t from, int64_t limit) {
      const auto now = esp_timer_get_time();
      if (from < 0 || now < previous || now < from) return Window::clock_fault;
      previous = now;
      return now - from < limit ? Window::open : Window::expired;
    };
    while (observation.frames() < Aec::kBaselineFrames) {
      if (!owner.load() || stop_.load()) return {"stopped_before_playback"};
      const auto baseline = window(start, 150'000);
      if (baseline != Window::open)
        return {.result = "baseline_unverified",
                .reference_failure = baseline == Window::clock_fault ? "baseline_clock"
                                                                     : "baseline_timeout"};
      if (const auto* reason = observation.pump_baseline())
        return {.result = "baseline_unverified", .reference_failure = reason};
      if (observation.frames() < Aec::kBaselineFrames) vTaskDelay(1);
    }
    if (const auto* reason = observation.begin_tone(kAecPlannedEnd))
      return {.result = "baseline_unverified", .reference_failure = reason};
    if (!owner.load() || stop_.load() || !audio.playback_begin())
      return {"amplifier_start_failed"};
    const auto began = esp_timer_get_time();
    unsigned blocks = 0;
    const char* reason = nullptr;
    while (blocks < kAecToneBlocks && owner.load() && !stop_.load()) {
      const auto offset = blocks == 0 ? 0 :
          blocks + 1 == kAecToneBlocks ? tone.size() - Aec::kFramesPerBlock : Aec::kFramesPerBlock;
      const auto playing = window(began, 2'750'000);
      if (playing != Window::open) {
        reason = playing == Window::clock_fault ? "playback_clock" : "playback_timeout";
        break;
      }
      if (!codec_.play_mono_24k(std::span(tone).subspan(offset, Aec::kFramesPerBlock))) {
        // A STOP latched between the loop guard and the codec admission can
        // prevent a write without faulting the transport.
        if (!stop_.load() || codec_.faulted()) reason = "tx_write";
        break;
      }
      ++blocks;
      if (blocks == 1) cue.pending.store(true);
      if (!owner.load() || stop_.load()) break;
      reason = observation.pump_playback(K151DisplayStop::observed_at_us);
      if (reason) break;
    }
    cue.pending.store(false);
    if (!reason && owner.load() && !stop_.load() && blocks == kAecToneBlocks) {
      if (codec_.wait_for_tx_tail(owner, owner, stop_)) {
        const bool quiet = audio.playback_end();
        return {.result = quiet ? "ended_without_screen_stop" : "cleanup_failed",
                .pcm_blocks = blocks, .dma_complete = true, .standby_confirmed = quiet,
                .reference_levels = observation.reference_levels(), .spectrum = observation.spectrum()};
      }
      reason = "tx_tail";
    }

    // Disable output before any post-STOP observation or wait.
    audio.stop();
    const bool quiet = audio.state() == AudioState::stopped && codec_.speaker_stop_tx_idle();
    if (!quiet)
      return {.result = "cleanup_failed", .pcm_blocks = blocks, .reference_failure = reason,
              .reference_levels = observation.reference_levels(), .spectrum = observation.spectrum()};
    Report report{.result = "reference_unverified", .pcm_blocks = blocks,
                  .standby_confirmed = true, .reference_failure = reason,
                  .reference_levels = observation.reference_levels(), .spectrum = observation.spectrum()};
    if (reason) return report;
    const auto sampled = K151DisplayStop::observed_at_us();
    if (!owner.load()) report.reference_failure = "host_revoked";
    else if (!stop_.load() || sampled < 0) report.reference_failure = "stop_not_sampled";
    else if (sampled < began) report.reference_failure = "stop_clock";
    else if (!cue.sent.load()) report.reference_failure = "cue_not_sent";
    else if (blocks == 0 || blocks == kAecToneBlocks) report.reference_failure = "stop_at_boundary";
    if (report.reference_failure) return report;
    const auto quiet_at = esp_timer_get_time();
    while (owner.load()) {
      const auto observe = window(quiet_at, 120'000);
      if (observe != Window::open) {
        report.reference_failure = observe == Window::clock_fault ? "post_stop_clock"
                                                                 : observation.incomplete_reason();
        return report;
      }
      report.reference_failure = observation.pump_after_stop(sampled);
      report.reference_levels = observation.reference_levels();
      report.post_stop_levels = observation.post_stop_levels();
      if (report.reference_failure) return report;
      if (auto captured = observation.result(sampled); captured && owner.load()) {
        report.result = "reference_cutoff_bracketed";
        report.aec = captured;
        return report;
      }
      vTaskDelay(1);
    }
    report.reference_failure = "host_revoked";
    return report;
  }
#else
  Report play(AudioGuard& audio, const std::atomic_bool& owner, K151SpeakerStopCue& cue) {
    int64_t previous = esp_timer_get_time();
    const auto began = previous;
    int64_t first_write = -1;
    bool transfer_fault = began < 0;
    bool write_rejected = false;
    unsigned blocks = 0;
    const auto sample_time = [&]() -> std::optional<uint64_t> {
      const auto now = esp_timer_get_time();
      if (now < 0 || now < previous) {
        transfer_fault = true;
        return std::nullopt;
      }
      previous = now;
      return static_cast<uint64_t>(now / 1000);
    };
    const auto write = [&](std::span<const int16_t> chunk) {
      if (!codec_.play_mono_24k(chunk)) {
        transfer_fault = true;
        write_rejected = true;
        return false;
      }
      ++blocks;
      if (first_write < 0) {
        if (!sample_time()) return false;
        first_write = previous;
        cue.pending.store(true);
      }
      return true;
    };
    bool queued = !transfer_fault;
    for (int i = 0; i < kRepetitions && queued; ++i)
      queued = stream_pcm_chunks_guarded(
          tone, static_cast<uint64_t>(began / 1000), stop_, owner, write, sample_time).has_value();

    cue.pending.store(false);
    if (queued && codec_.wait_for_tx_tail(owner, owner, stop_)) {
      const bool quiet = audio.playback_end();
      return {quiet ? "completed_no_stop" : "cleanup_failed", {}, blocks, true, quiet};
    }
    const auto returned = esp_timer_get_time();
    const auto sampled = K151DisplayStop::observed_at_us();
    const bool window = cue.sent.load() && !queued && !transfer_fault && owner.load() && stop_.load() &&
                        returned >= previous;
    audio.stop();
    // AudioGuard returns stopped only after amplifier standby and physical
    // channel idle both pass. A write fault invalidates that witness.
    if (audio.state() != AudioState::stopped) {
      Report failure{"cleanup_failed", {}, blocks};
      failure.stop.pcm_write_rejected = write_rejected;
      if (window && owner.load() && codec_.speaker_stop_reset_latch_verified() &&
          codec_.speaker_stop_tx_idle()) {
        failure.stop.tx_idle_observed = true;
        failure.stop.reset_idle_us = sampled_stop_elapsed_us(
            first_write, sampled, returned, esp_timer_get_time());
      }
      return failure;
    }
    if (window && owner.load()) {
      const auto elapsed = sampled_stop_elapsed_us(
          first_write, sampled, returned, esp_timer_get_time());
      if (elapsed) return {"screen_stop_and_standby_observed", elapsed, blocks, false, true};
    }
    const char* result = "transfer_failed";
    if (!transfer_fault) {
      if (!owner.load()) result = "host_stopped";
      else if (stop_.load()) {
        if (blocks == 0) result = "screen_stop_before_playing";
        else result = queued ? "screen_stop_after_queue" : "screen_stop_timing_unverified";
      }
    }
    Report report{result, {}, blocks, false, true};
    report.stop.pcm_write_rejected = write_rejected;
    return report;
  }
#endif

  bool release_panel() {
    if (stop_owned_ && !K151DisplayStop::disarm()) return false;
    if (!panel_.shutdown()) return false;
    if (lvgl_owned_) lv_deinit();
    return !bus_ || i2c_del_master_bus(bus_) == ESP_OK;
  }

  const std::atomic_bool& stop_ = K151DisplayStop::flag();
  K151CodecPort codec_;
  K151LcdPanel panel_{stop_};
  i2c_master_bus_handle_t bus_ = nullptr;
  bool stop_owned_ = false;
  bool lvgl_owned_ = false;
};

void report_k151_speaker_stop_probe(const std::atomic_bool& owner, K151AudioBoardEvidence evidence,
                                   K151SpeakerStopCue& cue) {
  // Stay alive on ambiguous release. The supervised one-shot ends in HOLD.
  static K151SpeakerStopProbe probe;
  const auto report = probe.run(owner, evidence, cue);
#ifdef STACKCHAN_K151_AEC_REFERENCE_PROBE
  print_aec_observations(report);
  char failure[48] = "null";
  if (report.failure_stage)
    std::snprintf(failure, sizeof(failure), "\"%s\"", report.failure_stage);
  char reference_failure[40] = "null";
  if (report.reference_failure)
    std::snprintf(reference_failure, sizeof(reference_failure), "\"%s\"", report.reference_failure);
  char timing[224] = "null";
  if (const auto& aec = report.aec) {
    std::snprintf(timing, sizeof(timing),
                "{\"gpio_sample_us\":%lld,\"rx_eof_us\":[%lld,%lld],"
                "\"stop_frames\":[%u,%u],\"cutoff_frames\":[%u,%u]}",
                static_cast<long long>(aec->sampled_us),
                static_cast<long long>(aec->bracket.before_us),
                static_cast<long long>(aec->bracket.after_us),
                unsigned(aec->bracket.first_frame), unsigned(aec->bracket.end_frame),
                unsigned(aec->cutoff.first_possible_frame), unsigned(aec->cutoff.quiet_by_frame));
  }
  char levels[224] = "null";
  const auto& measured = report.reference_levels;
  if (measured.playback_windows && !report.aec)
    std::snprintf(levels, sizeof(levels),
        "{\"playback_windows\":%u,\"baseline_energy_max\":%llu,\"playback_energy_max\":%llu,"
        "\"tone_energy_max\":%llu,\"energy_windows\":%u,\"coherent_windows\":%u,"
        "\"longest_tone_run\":%u}",
        unsigned(measured.playback_windows),
        static_cast<unsigned long long>(measured.baseline_energy_max),
        static_cast<unsigned long long>(measured.playback_energy_max),
        static_cast<unsigned long long>(measured.tone_energy_max),
        unsigned(measured.energy_pass_windows), unsigned(measured.coherent_windows),
        unsigned(measured.longest_tone_run));
  std::printf("{\"aec_stop_trial\":\"K151_AEC_REFERENCE_STOP_V1\",\"result\":\"%s\","
              "\"sample_rate_hz\":24000,\"pcm_blocks\":%u,\"standby_confirmed\":%s,"
              "\"operating_admission\":false,\"failure_stage\":%s,\"reference_timing\":%s,"
              "\"screen_stop_sampled\":%s,\"reference_failure\":%s,\"reference_levels\":%s}\n",
              report.result, report.pcm_blocks, report.standby_confirmed ? "true" : "false",
              failure, timing, report.stop.screen_stop_sampled ? "true" : "false",
              reference_failure, levels);
#else
  char delta[12] = "null";
  char reset_delta[12] = "null";
  if (report.sampled_us)
    std::snprintf(delta, sizeof(delta), "%lu", static_cast<unsigned long>(*report.sampled_us));
  if (report.stop.reset_idle_us)
    std::snprintf(reset_delta, sizeof(reset_delta), "%lu",
                  static_cast<unsigned long>(*report.stop.reset_idle_us));
  const auto flag = [](bool value) { return value ? "true" : "false"; };
  std::printf("{\"speaker_probe\":\"K151_SPEAKER_STOP_V3\",\"result\":\"%s\","
              "\"pcm_blocks\":%u,\"dma_complete\":%s,\"standby_confirmed\":%s,"
              "\"sample_to_standby_us\":%s,\"stop_diagnostic\":{\"screen_stop_sampled\":%s,"
              "\"pcm_write_rejected\":%s,\"cleanup_stage\":%u,\"reset_latch_verified\":%s,"
              "\"tx_idle_observed\":%s,\"sample_to_reset_idle_us\":%s},"
              "\"operating_admission\":false}\n",
              report.result, report.pcm_blocks, flag(report.dma_complete), flag(report.standby_confirmed),
              delta, flag(report.stop.screen_stop_sampled), flag(report.stop.pcm_write_rejected),
              unsigned(report.stop.cleanup_stage), flag(report.stop.reset_latch_verified),
              flag(report.stop.tx_idle_observed), reset_delta);
#endif
}
} // namespace stackchan::standalone
