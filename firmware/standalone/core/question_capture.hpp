// SPDX-License-Identifier: MIT
// Deterministic, bounded offline PCM question segmenter (not neural VAD).
// A calibrated acoustic VAD and real microphone driver are still required.
#pragma once

#include "audio_wipe.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <span>

namespace stackchan::standalone {

enum class CaptureResult { listening, speech_started, ready, rejected, awaiting_quiet };

class QuestionCapture final {
 public:
  static constexpr size_t kFrame = 480; // 20ms at 24kHz mono PCM16
  static constexpr size_t kMaxSamples = 192000; // 8s, same as voice API
  static constexpr size_t kMaxFrames = kMaxSamples / kFrame;
  static constexpr size_t kSettleFrames = 5; // 100 ms after playback.
  static constexpr size_t kInterruptSettleFrames = 3; // 60 ms with a known speaker level.
  static constexpr size_t kStartFrames = 3; // 60ms continuous energy
  static constexpr size_t kEndFrames = 25; // 500ms below the energy threshold
  static constexpr size_t kInitialQuietFrames = kEndFrames;
  // Conversation mode. On the robot, pauses of 580 and 600 ms after a clause cut two
  // questions in half, so wait a full second. Keep 200 ms of it for soft endings.
  static constexpr size_t kPatientEndFrames = 50;
  static constexpr size_t kKeptEndFrames = 10;
  // With a listener that understands the words, the pause may be this short or long.
  static constexpr size_t kShortestEndFrames = 30, kLongestEndFrames = 75; // 600 ms, 1.5 s
  static constexpr uint32_t kDefaultMinRms = 300;
  // Below the session's 8 s recording deadline, with room for scheduling.
  static constexpr size_t kLongQuestionSamples = 370 * kFrame;
  // Sound that is sent while it is spoken has no size limit of its own. Let people
  // finish a longer story.
  static constexpr size_t kStorySamples = 750 * kFrame; // 15 s
  static constexpr size_t kMaxStorySamples = 800 * kFrame;
  // Conversation mode only. A click or one loud syllable must not close the
  // question: wait for this much voice, or this much recording in total.
  static constexpr size_t kMinVoicedFrames = 15; // 300 ms
  static constexpr size_t kMaxSparseSamples = 150 * kFrame; // 3 s
  // Speech must stand out from the quiet just before it, but a calm room does
  // not need the full default level.
  static constexpr uint32_t kLowestMinRms = 80;
  static constexpr uint32_t kSpeechOverNoise = 3;
  static constexpr uint64_t kFarther = 16; // 12 dB below the voice so far.
  // Soft first syllables come before the level is reached. Keep this much.
  static constexpr size_t kLeadSamples = 25 * kFrame; // 500 ms
  // going_on: somebody is already speaking, to a robot that has just fallen silent.
  // Listens at once, as sensitively as for the question before.
  // after_answer: as after_quiet, but people reply before the quiet is over. A voice
  // about as loud as in the question before is kept from its first syllable.
  enum class Start { immediate, after_quiet, going_on, after_answer };
  static constexpr size_t kReplyFrames = 12; // 240 ms more voice than quiet.
  static constexpr uint64_t kReplyBelow = 16; // 12 dB below the voice before.
  // The microphone starts with a crack far louder than the person. It lasts a few
  // frames, must not reach the service and says nothing about how loud people speak.
  static constexpr uint64_t kCrackAbove = 16; // 12 dB above the voice before.
  static constexpr size_t kCrackFrames = 25;
  using Buffer = std::unique_ptr<int16_t[], void (*)(int16_t*)>;
  // Return exactly this many samples with their matching deleter, or an empty buffer.
  using Allocator = Buffer (*)(size_t samples) noexcept;

  static Buffer allocate_host_pcm(size_t samples) noexcept {
    return {new (std::nothrow) int16_t[samples],
            [](int16_t* pcm) { delete[] pcm; }};
  }

  // Fixed energy threshold is only a synthetic-test policy; site calibration
  // and background-noise immunity are not provided by this class.
  explicit QuestionCapture(uint32_t min_rms = kDefaultMinRms,
                           Allocator allocate = allocate_host_pcm,
                           Start start = Start::immediate)
      : min_rms_(min_rms), allocate_(allocate), start_(start), state_(initial_state()) {}
  ~QuestionCapture() { wipe_pcm(used_samples()); }

  bool prepare() {
    if (state_ == CaptureResult::rejected || min_rms_ == 0) return false;
    if (!samples_ && allocate_) samples_ = allocate_(story_ ? kMaxStorySamples : kMaxSamples);
    return static_cast<bool>(samples_);
  }

  // Off by default. The conversation loop answers what it heard so far instead
  // of treating a long question as a fault. The session deadline bounds the
  // wait before speech, so those frames do not count against the question.
  void answer_long_questions(bool enabled) { answer_long_ = enabled; }
  // Conversation mode, before arming.
  void allow_stories(bool enabled) {
    reset();
    story_ = enabled;
  }
  // Conversation mode: how long a pause ends this question. Back to the patient
  // default with every new question. `words` means that this is no mere click.
  void end_after(size_t quiet_frames, bool words) {
    end_frames_ = std::clamp(quiet_frames, kShortestEndFrames, kLongestEndFrames);
    words_ = words;
  }
  // Conversation mode: enough was heard, whatever still sounds.
  CaptureResult finish() {
    if (state_ == CaptureResult::speech_started) state_ = CaptureResult::ready;
    return state_;
  }
  // Frames since the last voice, and voiced frames in a row, once speech has begun.
  size_t pause_frames() const { return started_ ? consecutive_silence_ : 0; }
  const std::array<uint64_t, 16>& opening() const { return opening_; }
  size_t voice_run() const { return started_ ? voice_run_ : 0; }

  CaptureResult push(std::span<const int16_t> pcm, bool stop,
                     bool speaker_active) {
    // A late STOP/playback signal must invalidate even a completed capture.
    // Never allow a previously ready buffer to be reused after cancellation.
    if (stop || speaker_active) return reject();
    if (state_ == CaptureResult::ready || state_ == CaptureResult::rejected)
      return state_;
    if (pcm.size() != kFrame || min_rms_ == 0) return reject();
    if ((started_ || !answer_long_) && ++frames_seen_ > (story_ ? kMaxStorySamples / kFrame : kMaxFrames)) return reject();
    uint64_t sum_sq = 0;
    for (const int16_t value : pcm) {
      const int64_t sample = value;
      sum_sq += static_cast<uint64_t>(sample * sample);
    }
    const uint64_t power = sum_sq / kFrame;
    // Beside a loud voice, a television or people farther away are the new silence.
    // The microphone has only just been switched on. That sound is dropped.
    if (cracks_ < opening_.size() && !started_) opening_[cracks_] = power;
    const bool crack = asker_power_ && !started_ && start_ != Start::after_quiet && cracks_ < kCrackFrames &&
                       power > asker_power_ * kCrackAbove;
    ++cracks_;
    const bool settling = (settling_ && settling_-- > 0) || crack;
    const bool voiced = !settling && power >= std::max(speech_power_, voice_power_ / kFarther);
    if (voiced && answer_long_ && state_ != CaptureResult::awaiting_quiet)
      voice_power_ = voice_power_ ? voice_power_ - voice_power_ / 16 + power / 16 : power;
    if (state_ == CaptureResult::awaiting_quiet) {
      if (start_ == Start::after_answer && asker_power_ && answer_long_) {
        if (!prepare()) return reject();
        if (!settling) keep_lead(pcm);
        if (!settling && power >= std::max(usual_power_, asker_power_ / kReplyBelow)) ++reply_frames_;
        else if (reply_frames_) --reply_frames_;
        if (reply_frames_ >= kReplyFrames) {
          started_ = true;
          voiced_frames_ = kReplyFrames;
          voice_power_ = asker_power_ / kReplyBelow;
          speech_power_ = usual_power_;
          state_ = CaptureResult::speech_started;
          return state_;
        }
      }
      // Discard transition input. The qualifying quiet frames count against
      // the same capture limit and are never retained as part of a question.
      if (voiced) {
        quiet_frames_ = 0;
        noise_ = 0;
      } else {
        noise_ += power;
        if (++quiet_frames_ == kInitialQuietFrames) {
          state_ = CaptureResult::listening;
          wipe_pcm(used_samples());
          used_ = 0;
          if (answer_long_) adapt_to_noise();
        }
      }
      return state_;
    }
    if (!started_ && !voiced) {
      consecutive_voice_ = 0;
      if (!answer_long_) {
        wipe_pcm(used_samples());
        used_ = 0;
        return CaptureResult::listening;
      }
      if (!prepare()) return reject();
      if (!settling) keep_lead(pcm);
      return CaptureResult::listening;
    }
    if (used_ > (story_ ? kMaxStorySamples : kMaxSamples) - pcm.size() || !prepare()) return reject();
    std::copy(pcm.begin(), pcm.end(), samples_.get() + used_);
    used_ += pcm.size();
    if (!started_) {
      if (++consecutive_voice_ < kStartFrames) return CaptureResult::listening;
      started_ = true;
      voiced_frames_ = kStartFrames;
      state_ = CaptureResult::speech_started;
      return state_;
    }
    if (voiced) {
      consecutive_silence_ = 0;
      ++voiced_frames_;
      ++voice_run_;
      return finish_long();
    }
    voice_run_ = 0;
    if (++consecutive_silence_ >= (answer_long_ ? end_frames_ : kEndFrames) &&
               (!answer_long_ || words_ || voiced_frames_ >= kMinVoicedFrames ||
                used_ >= kMaxSparseSamples)) {
      const size_t tail =
          (answer_long_ ? consecutive_silence_ - kKeptEndFrames : kEndFrames) * kFrame;
      wipe_pcm(used_samples().last(tail));
      used_ -= tail;
      if (used_ == 0) return reject();
      state_ = CaptureResult::ready;
    }
    return finish_long();
  }

  std::span<const int16_t> audio() const {
    return state_ == CaptureResult::ready ?
        std::span<const int16_t>(samples_.get(), used_) : std::span<const int16_t>{};
  }
  // Everything kept since the first syllable, also while the question goes on.
  std::span<const int16_t> recorded() const {
    return started_ ? std::span<const int16_t>(samples_.get(), used_) : std::span<const int16_t>{};
  }
  CaptureResult status() const { return state_; }
  Start start_policy() const { return start_; }
  void reset(Start start) {
    start_ = start;
    reset();
  }
  void reset() {
    // A noise taken for a question must not make the next one easier.
    if (started_ && voice_power_) asker_power_ = std::max(voice_power_, asker_power_ / 2);
    wipe_pcm(used_samples());
    samples_.reset();
    used_ = frames_seen_ = quiet_frames_ = consecutive_voice_ = consecutive_silence_ = 0;
    voiced_frames_ = voice_run_ = reply_frames_ = cracks_ = 0;
    end_frames_ = kPatientEndFrames;
    words_ = false;
    noise_ = 0;
    speech_power_ = start_ == Start::going_on ? usual_power_ : static_cast<uint64_t>(min_rms_) * min_rms_;
    started_ = false;
    voice_power_ = 0;
    // Only after playback has stopped. Preserve the first 40 ms that used
    // to be discarded on a confirmed interruption; still reject startup peaks.
    settling_ = start_ == Start::going_on && asker_power_ && answer_long_ ? kInterruptSettleFrames :
                start_ == Start::going_on || start_ == Start::after_answer ? kSettleFrames : 0;
    state_ = initial_state();
  }
 private:
  CaptureResult initial_state() const {
    return start_ == Start::after_quiet || start_ == Start::after_answer ? CaptureResult::awaiting_quiet : CaptureResult::listening;
  }
  std::span<int16_t> used_samples() { return {samples_.get(), used_}; }
  CaptureResult reject() {
    reset();
    state_ = CaptureResult::rejected;
    return state_;
  }
  CaptureResult finish_long() {
    if (answer_long_ && used_ >= (story_ ? kStorySamples : kLongQuestionSamples)) state_ = CaptureResult::ready;
    return state_;
  }
  void keep_lead(std::span<const int16_t> pcm) {
    if (used_ >= kLeadSamples) {
      const size_t drop = used_ - kLeadSamples + pcm.size();
      std::copy(samples_.get() + drop, samples_.get() + used_, samples_.get());
      wipe_pcm(used_samples().last(drop));
      used_ -= drop;
    }
    std::copy(pcm.begin(), pcm.end(), samples_.get() + used_);
    used_ += pcm.size();
  }
  void adapt_to_noise() {
    constexpr auto lowest = static_cast<uint64_t>(kLowestMinRms) * kLowestMinRms;
    const uint64_t wanted = noise_ / kInitialQuietFrames * kSpeechOverNoise * kSpeechOverNoise;
    usual_power_ = speech_power_ = std::min(speech_power_, std::max(wanted, lowest));
  }
  uint32_t min_rms_;
  uint64_t speech_power_ = static_cast<uint64_t>(min_rms_) * min_rms_;
  uint64_t usual_power_ = speech_power_;
  uint64_t noise_ = 0, voice_power_ = 0, asker_power_ = 0;
  Allocator allocate_;
  Start start_;
  Buffer samples_{nullptr, nullptr};
  size_t used_ = 0, settling_ = 0;
  size_t frames_seen_ = 0;
  size_t quiet_frames_ = 0;
  size_t consecutive_voice_ = 0;
  size_t consecutive_silence_ = 0;
  size_t voiced_frames_ = 0;
  size_t voice_run_ = 0, reply_frames_ = 0, cracks_ = 0;
  std::array<uint64_t, 16> opening_{}; // Mean power of the first frames, for the report.
  size_t end_frames_ = kPatientEndFrames;
  bool started_ = false;
  bool words_ = false;
  bool answer_long_ = false;
  bool story_ = false;
  CaptureResult state_;
};

}  // namespace stackchan::standalone
