// SPDX-License-Identifier: MIT
// Dormant single-owner assembly of existing wake and question controllers.
// Local bootstrap supplies *live* readiness; no hardware/API setup or consent
// is manufactured here. app_main does not construct this class.
#pragma once
#include "end_trace.hpp"
#include "native_wake_controller.hpp"
#include "voice_turn_coordinator.hpp"
#include <functional>
#include <utility>

namespace stackchan::standalone {
enum class NativeVoiceStep {
  listening, questioning, answered, cooldown, stopped, waiting_network, trial_standby, reboot_ready,
  model_check, budget_wait, turn_failed, alarm
};

class NativeVoiceLoop final {
 public:
  static constexpr uint64_t kFollowUpWindowMs = 8000;
  static constexpr unsigned kMaxFollowUps = 20;
  // All optional. Each call runs on the audio owner task.
  struct Extras {
    std::function<bool()> follow_up_wanted;    // After an answered turn.
    std::function<void(bool)> question_opened; // True without a wake word.
    std::function<bool(uint64_t)> alarm_due;   // Consumes a due local alarm.
    std::function<bool(uint64_t)> play_alarm;  // Guarded local sound.
    std::function<bool()> network_down;        // Without it, a lost link ends the loop.
    std::function<bool(uint64_t, uint64_t)> first_due;   // The robot may start a conversation now.
    std::function<bool(uint64_t, uint64_t)> speak_first; // False when nothing was said.
    std::function<bool()> talked_over;    // Somebody interrupted the latest answer.
    std::function<void(bool)> went_on;    // Whether a question followed that.
  };
  // Continuous owner loop only, before the first poll.
  bool configure(Extras extras) {
    if (started_ || faulted_) return false;
    extras_ = std::move(extras);
    return true;
  }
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
    if (started_ && between_turns() && network_down()) return wait_for_network(now_ms);
    // A question in progress goes on without a link and then fails by itself.
    if (reported_trial_standby_ || !((turn_.active() && network_down()) || live_ready())) {
      // The link may have been lost a moment ago.
      if (started_ && between_turns() && network_down()) return wait_for_network(now_ms);
      return cancel();
    }
    started_ = true;
    session_.tick(now_ms);
    if (turn_.active()) {
      if (wake_.active()) return cancel();
      const auto result = turn_.poll(now_ms, unix_seconds, models,
                                     [this] { return live_ready(); });
      if (result == VoiceTurnStep::answered) {
        follow_up_ = follow_ups_ < kMaxFollowUps && extras_.follow_up_wanted &&
                     extras_.follow_up_wanted();
        note_interruption(true);
        return NativeVoiceStep::answered;
      }
      if (result == VoiceTurnStep::no_speech) {
        note_interruption(false);
        return NativeVoiceStep::cooldown;
      }
      if (result == VoiceTurnStep::failed) {
        note_interruption(false);
        return NativeVoiceStep::turn_failed;
      }
      if (result == VoiceTurnStep::aborted || result == VoiceTurnStep::inactive)
        return cancel();
      return NativeVoiceStep::questioning;
    }
    if (session_.state() == State::cooldown) return NativeVoiceStep::cooldown;
    if (session_.state() != State::wake_wait) return cancel();
    if (extras_.alarm_due && extras_.alarm_due(now_ms)) {
      if (!wake_.pause() || !extras_.play_alarm || !extras_.play_alarm(now_ms) ||
          (!network_down() && !live_ready()))
        return cancel();
      return NativeVoiceStep::alarm;
    }
    if (extras_.first_due && extras_.speak_first && !network_down() && !follow_up_ &&
        ledger_.standby_wait_seconds(unix_seconds) == 0U && extras_.first_due(now_ms, unix_seconds)) {
      if (!wake_.pause()) return cancel();
      follow_up_ = extras_.speak_first(now_ms, unix_seconds) && extras_.follow_up_wanted &&
                   extras_.follow_up_wanted();
      note_interruption(true);
      if (!network_down() && !live_ready()) return cancel();
      follow_ups_ = 0;
      return NativeVoiceStep::answered;
    }
    if (!wake_.active()) {
      // Check before opening a new mic stream, including on a restored boot.
      // Never hold an old question, permit or wake event across this pause.
      const auto wait = ledger_.standby_wait_seconds(unix_seconds);
      if (!wait || unix_seconds < last_wait_epoch_) return cancel();
      wait_seconds_ = *wait;
      if (wait_seconds_) {
        follow_up_ = false; // Never open a microphone late for an old answer.
        last_wait_epoch_ = unix_seconds;
        return NativeVoiceStep::budget_wait;
      }
      last_wait_epoch_ = 0;
      if (std::exchange(follow_up_, false)) {
        const auto epoch = wake_.follow_up(now_ms, kFollowUpWindowMs);
        ++follow_ups_;
        if (!epoch || !open_question(*epoch, now_ms, true)) return cancel();
        return NativeVoiceStep::questioning;
      }
      if (!wake_.begin(now_ms) || (!network_down() && !live_ready())) return cancel();
    }
    if (ledger_.paid_trial_spent()) {
      // Prove the normal wake rearm after cooldown without reading a second turn.
      reported_trial_standby_ = true;
      return NativeVoiceStep::trial_standby;
    }
    const auto event = wake_.poll(now_ms);
    if (event.step == NativeWakeStep::listening && network_down()) return wait_for_network(now_ms);
    if (!network_down() && !live_ready()) return cancel();
    if (event.step == NativeWakeStep::detected) {
      follow_ups_ = 0;
      if (!event.epoch || !open_question(*event.epoch, now_ms, false)) return cancel();
      return NativeVoiceStep::questioning;
    }
    if (event.step != NativeWakeStep::listening) return cancel();
    return NativeVoiceStep::listening;
  }

  uint32_t budget_wait_seconds() const { return wait_seconds_; }

  NativeVoiceStep cancel(unsigned line = __builtin_LINE()) {
    if (faulted_) return NativeVoiceStep::stopped;
    EndTrace::note(EndTrace::Part::loop, line);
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
  bool between_turns() const {
    return !turn_.active() &&
           (session_.state() == State::wake_wait || session_.state() == State::cooldown);
  }
  // Only a lost link or an old clock. STOP, consent, model and speaker faults
  // are left to live_ready().
  bool network_down() const {
    return extras_.network_down && !reported_trial_standby_ && !stop_.load() && consent_.load() &&
           model_.ready() && !busy_.load() && extras_.network_down();
  }
  // The microphone is closed, and the conversation and a running timer are kept.
  // The next poll with a network listens again.
  NativeVoiceStep wait_for_network(uint64_t now_ms) {
    session_.tick(now_ms);
    follow_up_ = false; // Never open a microphone late for an old answer.
    if (!wake_.pause()) return cancel();
    if (session_.state() == State::wake_wait && extras_.alarm_due && extras_.alarm_due(now_ms)) {
      if (!extras_.play_alarm || !extras_.play_alarm(now_ms)) return cancel();
      return NativeVoiceStep::alarm;
    }
    return NativeVoiceStep::waiting_network;
  }
  // Tells how the question after an interruption ended, and looks for a new one.
  void note_interruption(bool answered) {
    if (std::exchange(going_on_, false) && extras_.went_on) extras_.went_on(answered);
    talked_over_ = answered && follow_up_ && extras_.talked_over && extras_.talked_over();
    if (talked_over_) session_.go_on();
  }
  bool open_question(uint64_t epoch, uint64_t now_ms, bool follow_up) {
    going_on_ = std::exchange(talked_over_, false) && follow_up;
    // After a cut the person is still talking. Start the guarded RX stream
    // before the Wi-Fi query and Live setup so these overlap with settling.
    if (!going_on_ && extras_.question_opened) extras_.question_opened(follow_up);
    const auto start = going_on_ ? QuestionCapture::Start::going_on :
                       follow_up ? QuestionCapture::Start::after_answer : QuestionCapture::Start::after_quiet;
    if (!turn_.arm(epoch, now_ms, start)) return false;
    if (going_on_ && extras_.question_opened) extras_.question_opened(true);
    return network_down() || live_ready();
  }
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
  Extras extras_;
  bool follow_up_ = false;
  bool talked_over_ = false, going_on_ = false;
  unsigned follow_ups_ = 0;
};
} // namespace stackchan::standalone
