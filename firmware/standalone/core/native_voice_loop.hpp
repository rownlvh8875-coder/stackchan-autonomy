// SPDX-License-Identifier: MIT
// Dormant single-owner assembly of existing wake and question controllers.
// Local bootstrap supplies *live* readiness; no hardware/API setup or consent
// is manufactured here. app_main does not construct this class.
#pragma once
#include "native_wake_controller.hpp"
#include "voice_turn_coordinator.hpp"
#include <functional>
#include <utility>

namespace stackchan::standalone {
enum class NativeVoiceStep {
  listening, questioning, answered, cooldown, stopped, waiting_network, trial_standby, reboot_ready,
  model_check, budget_wait, turn_failed
};

class NativeVoiceLoop final {
 public:
  NativeVoiceLoop(Session& session, PersistentGuard& ledger,
                  NativeWakeController& wake, VoiceTurnCoordinator& turn,
                  AudioGuard& audio, NativeWakePort& model,
                  const std::atomic_bool& stop, const std::atomic_bool& consent,
                  const std::atomic_bool& speaker_busy,
                  std::function<bool()> live_readiness)
      : session_(session), ledger_(ledger), wake_(wake), turn_(turn),
        audio_(audio), model_(model), stop_(stop), consent_(consent),
        busy_(speaker_busy), readiness_(std::move(live_readiness)) {}
  NativeVoiceLoop(const NativeVoiceLoop&) = delete;
  NativeVoiceLoop& operator=(const NativeVoiceLoop&) = delete;
  ~NativeVoiceLoop() { if (started_) (void)cancel(); }

  // Serialize on the audio owner task. The caller supplies monotonic time,
  // paces wake polls within the existing 100ms bound and handles physical STOP
  // independently of this synchronous task (including during TLS/playback).
  NativeVoiceStep poll(uint64_t now_ms, uint64_t unix_seconds,
                       const VoiceModelConfig& models) {
    if (faulted_) return NativeVoiceStep::stopped;
    if (reported_trial_standby_ || !live_ready()) return cancel();
    started_ = true;
    session_.tick(now_ms);
    if (turn_.active()) {
      if (wake_.active()) return cancel();
      const auto result = turn_.poll(now_ms, unix_seconds, models,
                                     [this] { return live_ready(); });
      if (result == VoiceTurnStep::answered) return NativeVoiceStep::answered;
      if (result == VoiceTurnStep::no_speech) return NativeVoiceStep::cooldown;
      if (result == VoiceTurnStep::failed) return NativeVoiceStep::turn_failed;
      if (result == VoiceTurnStep::aborted || result == VoiceTurnStep::inactive)
        return cancel();
      return NativeVoiceStep::questioning;
    }
    if (session_.state() == State::cooldown) return NativeVoiceStep::cooldown;
    if (session_.state() != State::wake_wait) return cancel();
    if (!wake_.active()) {
      // Check before opening a new mic stream, including on a restored boot.
      // Never hold an old question, permit or wake event across this pause.
      const auto wait = ledger_.standby_wait_seconds(unix_seconds);
      if (!wait || unix_seconds < last_wait_epoch_) return cancel();
      wait_seconds_ = *wait;
      if (wait_seconds_) {
        last_wait_epoch_ = unix_seconds;
        return NativeVoiceStep::budget_wait;
      }
      last_wait_epoch_ = 0;
      if (!wake_.begin(now_ms) || !live_ready()) return cancel();
    }
    if (ledger_.paid_trial_spent()) {
      // Prove the normal wake rearm after cooldown without reading a second turn.
      reported_trial_standby_ = true;
      return NativeVoiceStep::trial_standby;
    }
    const auto event = wake_.poll(now_ms);
    if (!live_ready()) return cancel();
    if (event.step == NativeWakeStep::detected) {
      if (!event.epoch ||
          !turn_.arm(*event.epoch, now_ms, QuestionCapture::Start::after_quiet) ||
          !live_ready())
        return cancel();
      return NativeVoiceStep::questioning;
    }
    if (event.step != NativeWakeStep::listening) return cancel();
    return NativeVoiceStep::listening;
  }

  uint32_t budget_wait_seconds() const { return wait_seconds_; }

  NativeVoiceStep cancel() {
    if (faulted_) return NativeVoiceStep::stopped;
    ledger_.stop();
    quiesce();
    return NativeVoiceStep::stopped;
  }

  bool finish_trial() {
    if (faulted_ || !reported_trial_standby_ || !live_ready()) return false;
    // Keep only the completed ledger checkpoint available to the owner task.
    quiesce();
    return !stop_.load() && consent_.load();
  }

 private:
  void quiesce() {
    faulted_ = true; // No implicit resume, retry, or re-use of a pending epoch.
    (void)wake_.cancel();
    (void)turn_.cancel();
    audio_.stop();
    session_.stop();
  }

  bool live_ready() const {
    return !stop_.load() && consent_.load() && readiness_ && readiness_() &&
           !stop_.load() && consent_.load() && model_.ready() && !busy_.load();
  }

  Session& session_; PersistentGuard& ledger_; NativeWakeController& wake_;
  VoiceTurnCoordinator& turn_; AudioGuard& audio_; NativeWakePort& model_;
  const std::atomic_bool& stop_; const std::atomic_bool& consent_;
  const std::atomic_bool& busy_;
  std::function<bool()> readiness_;
  bool started_ = false, faulted_ = false;
  uint32_t wait_seconds_ = 0;
  uint64_t last_wait_epoch_ = 0;
  bool reported_trial_standby_ = false;
};
} // namespace stackchan::standalone
