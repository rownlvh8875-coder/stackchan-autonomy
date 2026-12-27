// SPDX-License-Identifier: MIT
// Single-threaded, compile-only voice-turn coordination. Does not start hardware.
#pragma once

#include "audio_guard.hpp"
#include "end_trace.hpp"
#include "live_voice.hpp"
#include "mic_frame_bridge.hpp"
#include "over_trace.hpp"
#include "wake_voice_entry.hpp"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>

namespace stackchan::standalone {

enum class VoiceTurnStep { inactive, waiting_for_speech, recording, answered, no_speech, aborted, failed };

// Orchestrates an ALREADY-approved and initialized audio guard after a wake
// event. The device transport and real speech models are separate tasks.
// Caller must serialize arm/poll/cancel; STOP is an atomic external latch.
class VoiceTurnCoordinator final {
 public:
  VoiceTurnCoordinator(Session& session, PersistentGuard& ledger,
                       VoiceDialogEntry& entry, MicFrameBridge& bridge,
                       AudioGuard& audio, const std::atomic_bool& stop,
                       const std::atomic_bool& consent,
                       const std::atomic_bool& speaker_busy,
                       QuestionCapture::Allocator allocate_question_pcm)
      : session_(session), ledger_(ledger), entry_(entry), bridge_(bridge),
        audio_(audio), stop_(stop), consent_(consent),
        speaker_busy_(speaker_busy),
        capture_(QuestionCapture::kDefaultMinRms, allocate_question_pcm) {}

  bool arm(uint64_t epoch, uint64_t now_ms,
           QuestionCapture::Start start = QuestionCapture::Start::immediate) {
    if (active_ || faulted_ || !audio_allowed() || audio_.state() != AudioState::idle)
      return false;
    session_.tick(now_ms);
    if (session_.state() != State::ready || session_.epoch() != epoch)
      return false;
    capture_.reset(start);
    if (live_ && start != QuestionCapture::Start::going_on) live_->discard_lead();
    if (!capture_.prepare() || !audio_allowed() || !audio_.capture_begin()) {
      abort();
      return false;
    }
    active_ = true;
    epoch_ = epoch;
    speech_started_ = false;
    return true;
  }

  // The native owner supplies its readiness check at capture and dialog
  // boundaries. Dialog and the transport also enforce cloud admission.
  VoiceTurnStep poll(uint64_t now_ms, uint64_t unix_seconds,
                     const VoiceModelConfig& models,
                     const std::function<bool()>& live_readiness = {}) {
    if (faulted_) return VoiceTurnStep::aborted;
    if (!active_) return VoiceTurnStep::inactive;
    if (!audio_allowed()) return abort();
    if (live_) live_->expire_lead();
    session_.tick(now_ms);
    if (session_.epoch() != epoch_) return abort();
    if (!speech_started_ && session_.state() == State::cooldown &&
        capture_.start_policy() != QuestionCapture::Start::immediate) {
      // A native wake without a question expired at the normal ready deadline.
      // Retire this epoch's unused permission and release the microphone.
      if (live_) live_->discard_lead();
      capture_.reset();
      ledger_.cancel_permit();
      if (!audio_.capture_end() || !ready(live_readiness) ||
          !audio_allowed() || session_.epoch() != epoch_ ||
          session_.state() != State::cooldown)
        return abort();
      active_ = false;
      epoch_ = 0;
      return VoiceTurnStep::no_speech;
    }
    if (session_.state() != State::ready && session_.state() != State::record)
      return abort();

    CaptureResult event = bridge_.capture(capture_);
    if (event == CaptureResult::rejected || !ready(live_readiness) ||
        !audio_allowed())
      return abort();

    if (event == CaptureResult::speech_started && !speech_started_) {
      if (!entry_.question_started(now_ms, epoch_)) return abort();
      speech_started_ = true;
      for (std::size_t i = 0; i < OpenTrace::level.size(); ++i)
        OpenTrace::level[i].store(static_cast<uint32_t>(std::sqrt(static_cast<float>(capture_.opening()[i]))));
      if (live_ && !live_->question_started(epoch_, unix_seconds,
          capture_.start_policy() == QuestionCapture::Start::going_on)) return abort();
    }
    if (live_) {
      live_->hear(capture_.recorded());
      if (event == CaptureResult::speech_started) {
        const auto pause = live_->pause(capture_.pause_frames(), capture_.voice_run());
        capture_.end_after(pause.frames, pause.words);
        if (live_->hears_only_noise(capture_.recorded().size())) event = capture_.finish();
      }
    }
    if (event == CaptureResult::ready) {
      if (!speech_started_ || session_.state() != State::record ||
          !audio_.capture_end() || !ready(live_readiness))
        return abort();
      active_ = false; // No more microphone reads while cloud stages run.
      const auto paused = static_cast<uint32_t>(capture_.pause_frames() * 20U);
      const bool okay = live_ ?
          live_->answer(epoch_, now_ms, capture_.recorded(), live_readiness) :
          entry_.answer_captured(capture_, epoch_, now_ms, unix_seconds, models, live_readiness);
      if (live_) {
        capture_.reset();
        TurnTrace::set(TurnTrace::Part::stt_ms, paused);
      }
      if (!okay) return recoverable(live_readiness, now_ms) ? VoiceTurnStep::failed : abort();
      return VoiceTurnStep::answered;
    }
    return speech_started_ ? VoiceTurnStep::recording :
                             VoiceTurnStep::waiting_for_speech;
  }

  VoiceTurnStep cancel() { return abort(); }
  // Off by default. The continuous owner loop may drop one unanswered question
  // and wait for a new wake word. Nothing is resent and no budget is refunded.
  // A question at the length limit is answered as heard so far.
  void recover_cloud_failures(bool enabled) {
    recover_cloud_ = enabled;
    capture_.answer_long_questions(enabled);
  }
  // Sends the question while it is spoken instead of in three steps afterwards.
  void use_live(LiveVoice* live) {
    live_ = live;
    capture_.allow_stories(live != nullptr);
    session_.allow_stories(live != nullptr);
  }
  bool faulted() const { return faulted_; }
  bool active() const { return active_; }
  bool has_question_audio() const { return !capture_.audio().empty(); }
  bool awaiting_quiet() const {
    return active_ && capture_.status() == CaptureResult::awaiting_quiet;
  }

 private:
  // A lost link shows up as a failed question at the first cloud stage.
  bool ready(const std::function<bool()>& live_readiness) const {
    return !live_readiness || live_readiness() || (recover_cloud_ && entry_.link_lost());
  }
  bool recoverable(const std::function<bool()>& live_readiness, uint64_t now_ms) {
    if (!recover_cloud_ || !session_.cloud_failed() || ledger_.fatal() ||
        audio_.state() != AudioState::idle || !audio_allowed() ||
        !ready(live_readiness) || !session_.recover_cloud_failure(now_ms))
      return false;
    ledger_.cancel_permit();
    speech_started_ = false;
    epoch_ = 0;
    return true;
  }

  bool audio_allowed() const {
    return !stop_.load() && consent_.load() && !speaker_busy_.load();
  }

  VoiceTurnStep abort(unsigned line = __builtin_LINE()) {
    EndTrace::note(EndTrace::Part::turn, line);
    faulted_ = true; // Fail-closed: only new owner-authorized lifecycle may reset.
    active_ = false;
    speech_started_ = false;
    epoch_ = 0;
    capture_.reset();
    if (live_) live_->cancel();
    audio_.stop();
    ledger_.cancel_permit();
    session_.stop();
    return VoiceTurnStep::aborted;
  }

  Session& session_;
  PersistentGuard& ledger_;
  VoiceDialogEntry& entry_;
  MicFrameBridge& bridge_;
  AudioGuard& audio_;
  const std::atomic_bool& stop_;
  const std::atomic_bool& consent_;
  const std::atomic_bool& speaker_busy_;
  QuestionCapture capture_;
  LiveVoice* live_ = nullptr;
  uint64_t epoch_ = 0;
  bool active_ = false;
  bool speech_started_ = false;
  bool faulted_ = false;
  bool recover_cloud_ = false;
};

} // namespace stackchan::standalone
