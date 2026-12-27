// SPDX-License-Identifier: MIT
// Owner-task side of a speech-to-speech question: budget, session states, local
// functions and playback while the answer is still arriving. The connection
// itself belongs to LiveTalk's network task.
#pragma once

#include "gpt_agent.hpp"
#include "interruption_lead.hpp"
#include "live_talk.hpp"
#include "live_health.hpp"
#include "over_trace.hpp"
#include "offline_voice_cycle.hpp"
#include "question_capture.hpp"
#include "spoken_korean.hpp"
#include "turn_trace.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <span>
#include <utility>
#include <vector>

namespace stackchan::standalone {

class LiveVoice final {
 public:
  using Turn = LiveTalk::Turn;
  // Enough sound to start with, and to go on with after a gap.
  static constexpr std::size_t kStartSamples = 24000 / 4;
  static constexpr uint64_t kAnswerWaitMs = 15000;
  // Now and then the service takes a question and never reacts. Ask once more.
  static constexpr uint64_t kSilentMs = 5000;
  // The service reacts to the start of a question at once. An open connection that
  // brings nothing for this long is dead, although nobody has told the robot.
  static constexpr uint64_t kDeadMs = 2000;
  static constexpr uint64_t kNoiseMs = 2500;
  // Nobody makes a noise as long as this that ends like a sentence.
  static constexpr std::size_t kSpokenSamples = 24000 * 7 / 5;
  static constexpr uint64_t kSlowUploadMs = 700;
  static constexpr std::size_t kNoiseSamples = 5 * 24000;
  // On a weak link, a few longer pauses are easier to follow than many short ones.
  static constexpr std::size_t kMostRefillSamples = 2 * 24000;
  // On a link that is slower than the voice, wait between two phrases and not within a
  // word: when less than this is left and it is quiet, until there is this much.
  static constexpr std::size_t kLowSamples = 24000 * 6 / 10, kPhraseSamples = 24000 * 8 / 10;
  static constexpr int kQuietPeak = 250;
  static constexpr unsigned kQuietBlocks = 5; // 50 ms
  static constexpr uint64_t kSlowAnswerMs = 1000;
  static constexpr uint64_t kLongestGapMs = 3000; // Without any new sound.
  static constexpr uint64_t kLongestRefillMs = 6000;
  static constexpr std::size_t kMaxSpokenSamples = 19 * 24000;

  struct Ports {
    std::function<uint64_t()> now_ms;
    std::function<void()> pause; // A few milliseconds for the other tasks.
    std::function<bool()> link_lost;
    std::function<void(uint64_t)> connect; // Opens a new conversation after close().
    std::function<void()> face_changed;
    // One picture as JPEG, on the owner task, or nothing. Never kept.
    std::function<std::vector<uint8_t>()> look;
    std::function<uint64_t()> unix_seconds;
    std::function<void(float)> voice_level; // Of the question, before its answer.
    std::function<bool()> talked_over; // Somebody speaks over the answer that is playing.
  };

  LiveVoice(Session& session, PersistentGuard& ledger, LiveTalk& talk, GptAgent& agent,
            VoiceSpeakerPort& speaker, const std::atomic_bool& stop, const std::atomic_bool& consent,
            const std::atomic_bool& trusted_time, Ports ports)
      : session_(session), ledger_(ledger), talk_(talk), agent_(agent), speaker_(speaker), stop_(stop),
        consent_(consent), time_(trusted_time), ports_(std::move(ports)) {}

  void attach(InterruptionLead& lead) { lead_ = &lead; }
  void discard_lead() { if (lead_) lead_->discard(); }
  void expire_lead() { if (lead_) lead_->expire(); }

  // The owner has just started to speak. The durable budget is charged before the
  // first sound leaves. False ends the session, as in the three-step path.
  bool question_started(uint64_t epoch, uint64_t unix_seconds, bool going_on = false) {
    if (!going_on || !interrupted_) discard_lead();
    prefix_ms_ = 0;
    interrupted_ = false;
    sent_ = 0;
    looked_ = charged_ = asked_ = noise_ = renewed_ = false;
    open_from_ = ports_.now_ms();
    if (link_lost()) { discard_lead(); return true; } // answer() fails this one question.
    if (!allowed() || !ledger_.reserve(unix_seconds, time_.load(), consent_.load(), epoch) ||
        !ledger_.authorize_step(PaidStage::transcribe, consent_.load(), time_.load()) ||
        !ledger_.authorize_step(PaidStage::respond, consent_.load(), time_.load()) ||
        !ledger_.authorize_step(PaidStage::synthesize, consent_.load(), time_.load())) {
      discard_lead();
      return false;
    }
    charged_ = true;
    // Only after fresh speech on the guarded post-standby microphone.
    // Feed the prefix directly to the normal resampler, never the retry copy.
    bool begun = false;
    if (lead_ && going_on && allowed() && !link_lost()) {
      prefix_ms_ = lead_->consume(epoch, [&](size_t ms) {
        begun = true;
        talk_.begin_question(ms);
      }, [&](std::span<const int16_t> part) {
        if (!allowed() || link_lost() || !time_.load()) return false;
        talk_.hear(part);
        return talk_.turn() == Turn::hearing;
      });
    }
    if (begun && !prefix_ms_) {
      // A lost socket can race the handoff. Retire this charged question
      // through the normal unsent path without retrying its tail.
      cancel();
      return allowed() && time_.load();
    }
    if (!begun) { discard_lead(); talk_.begin_question(); }
    return true;
  }
  // Ask already in a short pause. The words then say whether the owner is done,
  // and the answer is ready by the time the microphone closes.
  static constexpr std::size_t kAskPause = 25, kGoesOnFrames = 3; // 20 ms frames.
  static constexpr std::size_t kStatementFrames = 50, kUnfinishedFrames = 70;

  // The whole recording so far. Only the new part is sent.
  void hear(std::span<const int16_t> recorded) {
    if (!charged_ || asked_ || recorded.size() <= sent_) return;
    renew_dead_connection();
    const auto fresh = recorded.subspan(sent_, (recorded.size() - sent_) / 240 * 240);
    talk_.hear(fresh);
    sent_ += fresh.size();
  }

  // The latest question left the robot late. Send less of the next one.
  bool slow_upload() const { return slow_upload_; }
  // The latest answer arrived more slowly than it was spoken.
  bool slow_answer() const { return slow_answer_; }

  // Sound goes on and on, and the service has heard no voice in it.
  bool hears_only_noise(std::size_t recorded_samples) {
    // Over a slow link the service hears the voice seconds later.
    const bool slow = slow_upload_ || slow_answer_ || renewed_ || talk_.prefers_small();
    if (charged_ && recorded_samples >= (slow ? 2 * kNoiseSamples : kNoiseSamples) && talk_.only_noise()) noise_ = true;
    return noise_;
  }

  // Call after hear(): how long a pause may be before this question ends.
  struct Pause {
    std::size_t frames = QuestionCapture::kPatientEndFrames;
    bool words = false; // Something was understood, however short.
  };
  Pause pause(std::size_t quiet_frames, std::size_t voiced_frames) {
    if (!charged_) return {};
    if (asked_ && voiced_frames >= kGoesOnFrames) {
      asked_ = false;
      talk_.resume_question();
    } else if (!asked_ && quiet_frames >= kAskPause) {
      asked_ = true;
      talk_.end_question();
    }
    if (!asked_) return {};
    const auto heard = talk_.heard();
    switch (speech::ending(heard)) {
      case speech::Ending::question: return {QuestionCapture::kShortestEndFrames, true};
      case speech::Ending::statement: return {kStatementFrames, true};
      case speech::Ending::unfinished: return {kUnfinishedFrames, true};
      default: return {QuestionCapture::kPatientEndFrames, !heard.empty()};
    }
  }

  // The owner consumes one result per completed attempt, including timeouts.
  std::optional<LiveResult> take_result() { return std::exchange(result_, std::nullopt); }
  // A detector hit on the final block is not necessarily an interrupted
  // answer. Publish the cut only after this playback's guarded completion.
  bool interrupted() const { return interrupted_; }

  bool answer(uint64_t epoch, uint64_t now_ms, std::span<const int16_t> recorded,
              const std::function<bool()>& live_readiness) {
    if (session_.state() != State::record || session_.epoch() != epoch) return false;
    result_.emplace();
    auto& stats = *result_;
    stats.rate = talk_.prefers_small() ? 8 : 16;
    stats.question = static_cast<uint16_t>(recorded.size() / 24U + prefix_ms_);
    if (!charged_ || link_lost()) {
      if (link_lost()) stats.end = LiveEnd::link_lost;
      session_.question_unsent(now_ms, epoch);
      return give_up();
    }
    charged_ = false;
    const float level = level_of(recorded);
    TurnTrace::begin(static_cast<uint32_t>(recorded.size() / 24U), static_cast<uint32_t>(level));
    if (ports_.voice_level) ports_.voice_level(level);
    if (!session_.recorded(now_ms, epoch, true, true, time_.load()) ||
        !session_.transcribed(now_ms, epoch, true)) return give_up();
    if (!std::exchange(asked_, false)) talk_.end_question();
    agent_.live_question();
    slow_upload_ = false;
    if (renewed_) stats.retry = 3;
    if (renewed_) TurnTrace::set(TurnTrace::Part::request, 3);
    const uint64_t asked = now_ms;
    uint64_t silent_from = now_ms;
    bool repeated = false;
    for (;;) {
      now_ms = ports_.now_ms();
      // A slow connection is not a silent service. The question waits for it.
      // Nor is a weak link that still carries the question away.
      if (talk_.phase() != LiveTalk::Phase::open || talk_.sending()) {
        silent_from = now_ms;
        slow_upload_ = now_ms - asked >= kSlowUploadMs;
        stats.upload = static_cast<uint16_t>(std::min<uint64_t>(now_ms - asked, 65535));
        TurnTrace::set(TurnTrace::Part::sent, static_cast<uint32_t>(now_ms - asked));
      }
      if (!allowed() || (!link_lost() && live_readiness && !live_readiness())) {
        session_.stop();
        return give_up();
      }
      session_.tick(now_ms);
      if (session_.state() != State::think || session_.epoch() != epoch) return give_up();
      run_calls(now_ms);
      const auto turn = talk_.turn();
      const auto ready = talk_.buffered();
      if (ready >= kStartSamples || (ready && turn != Turn::waiting)) break;
      if (turn == Turn::done) { // Nothing to say, for example to words not meant for the robot.
        const bool closed = session_.thought(now_ms, epoch, true) &&
            session_.synthesized(now_ms, epoch, true) && session_.played(now_ms, epoch, true);
        stats.end = LiveEnd::silent;
        finish_conversation(now_ms);
        return closed;
      }
      // A question that went out again in one piece takes longer to be heard, and a long
      // one that nobody heard is asked once more.
      const bool spoken = !noise_ && recorded.size() >= kSpokenSamples;
      const bool unheard = talk_.only_noise();
      const bool soon = agent_.following_up() && !repeated && !renewed_;
      const bool silent = turn == Turn::waiting && !talk_.alive() &&
          now_ms - silent_from >= (!talk_.messages() ? kDeadMs : unheard && soon ? kNoiseMs : kSilentMs);
      // Only a noise, and nobody waits for a reply to it. After an answer that is
      // likelier than a slow service.
      const auto patience = noise_ ? 0 : soon ? kNoiseMs : kSilentMs;
      if (turn == Turn::waiting && unheard && (!spoken || repeated) && now_ms - silent_from >= patience) {
        const bool closed = session_.thought(now_ms, epoch, true) &&
            session_.synthesized(now_ms, epoch, true) && session_.played(now_ms, epoch, true);
        stats.end = LiveEnd::silent;
        ledger_.cancel_permit();
        agent_.live_failed();
        talk_.close();
        return closed;
      }
      if (!prefix_ms_ && !repeated && !link_lost() && ports_.connect && !talk_.alive() && (silent || turn == Turn::failed)) {
        // The same question on a new connection. It was charged once and stays so.
        repeated = true;
        stats.retry = silent ? 1 : 2;
        TurnTrace::set(TurnTrace::Part::request, silent ? 1 : 2);
        TurnTrace::set(TurnTrace::Part::cert, talk_.messages());
        talk_.close();
        ports_.connect(now_ms);
        stats.rate = talk_.prefers_small() ? 8 : 16;
        talk_.begin_question();
        sent_ = 0;
        charged_ = true;
        hear(recorded);
        charged_ = false;
        talk_.end_question();
        continue;
      }
      if (turn != Turn::waiting || now_ms - asked >= kAnswerWaitMs) {
        if (link_lost()) stats.end = LiveEnd::link_lost;
        else if (now_ms - asked >= kAnswerWaitMs)
          stats.end = talk_.sending() || talk_.phase() != LiveTalk::Phase::open ?
                      LiveEnd::upload_timeout : LiveEnd::reply_timeout;
        TurnTrace::set(TurnTrace::Part::bridge, talk_.messages());
        TurnTrace::set(TurnTrace::Part::transport, 10U + static_cast<uint32_t>(talk_.phase()) + (talk_.alive() ? 10U : 0U));
        (void)session_.thought(now_ms, epoch, false);
        return give_up();
      }
      ports_.pause();
    }
    stats.reply = static_cast<uint16_t>(std::min<uint64_t>(now_ms - asked, 65535));
    TurnTrace::set(TurnTrace::Part::gpt_ms, static_cast<uint32_t>(now_ms - asked));
    TurnTrace::set(TurnTrace::Part::stage, 4);
    if (!session_.thought(now_ms, epoch, true) || !session_.synthesized(now_ms, epoch, true) ||
        (live_readiness && !link_lost() && !live_readiness())) {
      session_.stop();
      return give_up();
    }
    show_feeling();
    Source source(*this);
    if (lead_ && allowed() && !link_lost()) lead_->begin();
    const auto played = speaker_.play_source24k(source, now_ms);
    stats.gaps = static_cast<uint16_t>(source.gap_ms);
    stats.played = static_cast<uint16_t>(source.length / 24 - source.gap_ms);
    TurnTrace::set(TurnTrace::Part::tts_ms, static_cast<uint32_t>(source.gap_ms));
    if (source.gap_ms >= kSlowAnswerMs) slow_answer_ = true;
    else if (!source.gap_ms && source.length >= 3 * 24000) slow_answer_ = false;
    const bool complete = played.complete && played.finished_ms >= now_ms;
    if (!session_.played(complete ? played.finished_ms : now_ms, epoch, complete)) return give_up();
    interrupted_ = complete && source.interrupted;
    if (lead_ && interrupted_ && allowed() && !link_lost()) lead_->seal(epoch + 1);
    else discard_lead();
    stats.end = source.interrupted ? LiveEnd::interrupted : source.cut ? LiveEnd::truncated : LiveEnd::finished;
    if (source.cut && !source.interrupted) {
      ledger_.cancel_permit();
      agent_.live_truncated(talk_.heard(), played.finished_ms);
    } else finish_conversation(played.finished_ms, source.interrupted ? source.spoken() : 100);
    if (source.cut) talk_.close(); // The rest of this answer must not reach the next one.
    return true;
  }

  // The robot starts a conversation itself, between two turns of the loop. One
  // question of the free limits. False when nothing was said; nothing is broken then.
  static constexpr uint64_t kFirstWaitMs = 6000;
  bool speak_first(uint64_t now_ms, uint64_t unix_seconds) {
    discard_lead();
    interrupted_ = false;
    if (!allowed() || link_lost() || !ports_.connect ||
        !ledger_.charge_live(unix_seconds, time_.load(), consent_.load())) return false;
    ports_.connect(now_ms);
    talk_.begin_text(GptAgent::first_words(unix_seconds));
    agent_.live_question();
    const uint64_t asked = now_ms;
    for (;;) {
      now_ms = ports_.now_ms();
      if (!allowed()) return give_up();
      run_calls(now_ms);
      const auto turn = talk_.turn();
      const auto ready = talk_.buffered();
      if (ready >= kStartSamples || (ready && turn != Turn::waiting)) break;
      if (turn != Turn::waiting || now_ms - asked >= kFirstWaitMs) return give_up();
      ports_.pause();
    }
    show_feeling();
    Source source(*this);
    const auto played = speaker_.play_source24k(source, now_ms);
    if (!played.complete) return give_up();
    interrupted_ = source.interrupted;
    if (source.cut && !source.interrupted) agent_.live_truncated("(네가 먼저 말을 걸었다)", played.finished_ms);
    else agent_.live_spoke_first(talk_.said(), played.finished_ms, source.interrupted ? source.spoken() : 100);
    if (source.cut) talk_.close();
    return true;
  }

  // A cancelled or failed question must not be continued by the service.
  void cancel() {
    discard_lead();
    prefix_ms_ = 0;
    interrupted_ = false;
    charged_ = asked_ = false;
    talk_.close();
  }

 private:
  // Of the voice, without the pauses.
  static float level_of(std::span<const int16_t> pcm) {
    constexpr std::size_t kFrame = QuestionCapture::kFrame;
    const auto power = [&](std::size_t at) {
      float sum = 0;
      for (const auto v : pcm.subspan(at, kFrame)) sum += static_cast<float>(v) * static_cast<float>(v);
      return sum / static_cast<float>(kFrame);
    };
    float loudest = 0, sum = 0;
    unsigned count = 0;
    for (std::size_t at = 0; at + kFrame <= pcm.size(); at += kFrame) loudest = std::max(loudest, power(at));
    for (std::size_t at = 0; at + kFrame <= pcm.size(); at += kFrame)
      if (const auto p = power(at); p * 10 >= loudest) {
        sum += p;
        ++count;
      }
    return count ? std::sqrt(sum / static_cast<float>(count)) : 0;
  }
  static constexpr std::size_t kFeelingSamples = 24000 / 5;
  // The face follows the words that are being spoken.
  void show_feeling() {
    if (agent_.live_speaking(talk_.heard(), talk_.said()) && ports_.face_changed) ports_.face_changed();
  }

  struct Source final : PcmSource {
    explicit Source(LiveVoice& voice) : voice(voice) {}
    Block next(std::span<int16_t> block) override {
      const auto now = voice.ports_.now_ms();
      if (length % kFeelingSamples == 0) voice.show_feeling();
      const auto turn = voice.talk_.turn();
      const auto ready = voice.talk_.buffered();
      const bool last = turn != Turn::waiting;
      if (!began) {
        began = now;
        for (auto& value : OpenTrace::link) value.store(0);
      }
      if (!complete) {
        OpenTrace::arrived.store(static_cast<uint32_t>((length + ready) / 24 - gap_ms));
        OpenTrace::arriving.store(static_cast<uint32_t>(now - began));
        complete = last;
      }
      // Local work, such as writing a note to flash, waits for a moment without sound.
      if (ready < block.size()) voice.run_calls(now, true);
      if (last && !ready) {
        cut |= turn == Turn::failed;
        return Block::end;
      }
      if (voice.ports_.talked_over && voice.ports_.talked_over()) {
        interrupted = cut = true;
        return Block::end;
      }
      if (length >= kMaxSpokenSamples) {
        cut = true;
        return Block::end;
      }
      const bool waited = in_gap && now - gap_from >= kLongestRefillMs;
      if (!last && (ready < block.size() || (in_gap && ready < (waited ? kStartSamples : refill)))) {
        if (!in_gap) {
          gap_from = news_at = now;
          refill = std::min(refill * 2, kMostRefillSamples);
        }
        in_gap = true;
        if (ready != std::exchange(waiting, ready)) news_at = now;
        if (now - news_at >= kLongestGapMs || waited) {
          cut = true;
          return Block::end;
        }
        gap_ms += block.size() / 24;
        length += block.size();
        return Block::gap;
      }
      in_gap = false;
      (void)voice.talk_.read(block);
      length += block.size();
      const bool loud = std::ranges::any_of(block, [](int16_t v) { return std::abs(int{v}) > kQuietPeak; });
      quiet = loud ? 0 : quiet + 1;
      if (!last && quiet >= kQuietBlocks && ready < kLowSamples && (gap_ms || voice.slow_answer_)) {
        in_gap = true;
        gap_from = news_at = now;
        refill = kPhraseSamples;
      }
      return Block::sound;
    }
    // About how much of the words that arrived has been heard, in percent.
    unsigned spoken() const {
      const auto sound = length - static_cast<std::size_t>(gap_ms) * 24;
      return static_cast<unsigned>(sound * 100 / (sound + voice.talk_.buffered() + 1));
    }
    LiveVoice& voice;
    std::size_t length = 0, refill = kStartSamples, waiting = 0;
    uint64_t began = 0, gap_from = 0, news_at = 0, gap_ms = 0;
    unsigned quiet = 0;
    bool complete = false, in_gap = false, cut = false, interrupted = false;
  };

  // While the owner still speaks, so that nobody notices. Everything said so far is
  // sent again. The question was charged once and stays so.
  void renew_dead_connection() {
    if (prefix_ms_) return; // Never retransmit the prefix or ask with just its tail.
    const auto now = ports_.now_ms();
    if (talk_.phase() != LiveTalk::Phase::open) open_from_ = now;
    if (renewed_ || now - open_from_ < kDeadMs || talk_.messages() || talk_.turn() != Turn::hearing ||
        !ports_.connect || link_lost()) return;
    renewed_ = true;
    talk_.close();
    ports_.connect(now);
    talk_.begin_question();
    sent_ = 0;
  }
  bool allowed() const { return !stop_.load() && consent_.load() && session_.cloud_enabled(); }
  bool link_lost() const { return ports_.link_lost && ports_.link_lost(); }
  bool give_up() {
    ledger_.cancel_permit();
    cancel();
    agent_.live_failed();
    return false;
  }
  void run_calls(uint64_t now_ms, bool speaking = false) {
    while (allowed() && !link_lost()) {
      const auto call = talk_.take_call(now_ms);
      if (!call) break;
      const auto heard = talk_.heard();
      if (heard.empty()) talk_.answer_call(*call, "하지 못했음: 요청을 듣지 못했어요.");
      else if (call->name == "look") look(*call, heard, speaking);
      else talk_.answer_call(*call, agent_.live_call(*call, heard, now_ms, ports_.unix_seconds ? ports_.unix_seconds() : 0));
    }
  }
  // The camera opens only for words that ask for it, for one picture.
  void look(const LiveCall& call, std::string_view heard, bool speaking) {
    if (!agent::asks_to_look(heard)) OpenTrace::unasked.fetch_add(1);
    else if (speaking) OpenTrace::busy.fetch_add(1);
    if (!agent::asks_to_look(heard)) return talk_.answer_call(call, "하지 못했음: 봐 달라고 말씀해 주셔야 볼 수 있어요.");
    // Taking a picture would interrupt the loudspeaker's clock.
    if (speaking || !ports_.look) return talk_.answer_call(call, "하지 못했음: 지금은 볼 수 없어요.");
    if (std::exchange(looked_, true)) return talk_.answer_call(call, "이번 질문의 촬영 기회를 이미 사용했어요.");
    auto jpeg = ports_.look();
    talk_.answer_call(call, jpeg.empty() ? "하지 못했음: 카메라에 아무것도 찍히지 않았음. 너무 어둡거나 카메라가 가려졌을 수 있음" : "사진을 한 장 찍었음", jpeg);
    wipe_audio_bytes(jpeg);
  }
  void finish_conversation(uint64_t now_ms, unsigned spoken = 100) {
    ledger_.cancel_permit();
    agent_.live_answered(talk_.heard(), talk_.said(), now_ms, spoken);
  }

  Session& session_;
  PersistentGuard& ledger_;
  LiveTalk& talk_;
  GptAgent& agent_;
  VoiceSpeakerPort& speaker_;
  const std::atomic_bool& stop_;
  const std::atomic_bool& consent_;
  const std::atomic_bool& time_;
  Ports ports_;
  std::size_t sent_ = 0;
  InterruptionLead* lead_ = nullptr;
  size_t prefix_ms_ = 0;
  std::optional<LiveResult> result_;
  bool looked_ = false;
  bool interrupted_ = false;
  bool slow_answer_ = false;
  uint64_t open_from_ = 0;
  bool renewed_ = false; // This question has already had a second connection.
  bool charged_ = false;
  bool noise_ = false;
  bool slow_upload_ = false;
  bool asked_ = false; // The service has been told that the question is over.
};

} // namespace stackchan::standalone
