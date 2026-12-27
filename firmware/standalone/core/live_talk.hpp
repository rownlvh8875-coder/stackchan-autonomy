// SPDX-License-Identifier: MIT
// One speech-to-speech conversation over one connection. The owner task hands in
// microphone sound and takes out the answer's sound; a second task does all
// network work in work(). No sockets, JSON or device I/O here.
#pragma once

#include "audio_wipe.hpp"
#include "live_wire.hpp"
#include "over_trace.hpp"
#include "stream_resampler.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace stackchan::standalone {

// Used on the network task only.
class LiveLink {
 public:
  enum class Read { message, nothing, lost };
  virtual ~LiveLink() = default;
  virtual bool open() = 0; // Connects and upgrades. Sends no conversation data.
  virtual bool send(std::string_view text) = 0;
  // Waits at most wait_ms when nothing arrives.
  virtual Read read(std::vector<uint8_t>& message, unsigned wait_ms) = 0;
  virtual void close() = 0;
};

class PcmRing {
 public:
  ~PcmRing() { close(); }
  bool open(std::size_t samples) {
    close();
    data_.reset(new (std::nothrow) int16_t[samples]);
    if (data_) size_ = samples;
    return size_ != 0;
  }
  void close() {
    clear();
    data_.reset();
    size_ = 0;
  }
  void clear() {
    if (data_ && count_) wipe_pcm({data_.get(), size_});
    first_ = count_ = 0;
  }
  // Takes everything or nothing.
  bool push(std::span<const int16_t> pcm) {
    if (pcm.size() > space()) return false;
    for (std::size_t done = 0; done < pcm.size();) {
      const auto at = (first_ + count_) % size_;
      const auto n = std::min(pcm.size() - done, size_ - at);
      std::copy_n(pcm.data() + done, n, data_.get() + at);
      done += n;
      count_ += n;
    }
    return true;
  }
  std::size_t pop(std::span<int16_t> out) {
    std::size_t done = 0;
    while (done < out.size() && count_) {
      const auto n = std::min({out.size() - done, size_ - first_, count_});
      std::copy_n(data_.get() + first_, n, out.data() + done);
      wipe_pcm({data_.get() + first_, n});
      first_ = (first_ + n) % size_;
      count_ -= n;
      done += n;
    }
    return done;
  }
  std::size_t count() const { return count_; }
  std::size_t space() const { return size_ - count_; }

 private:
  std::unique_ptr<int16_t[]> data_;
  std::size_t size_ = 0, first_ = 0, count_ = 0;
};

class LiveTalk final {
 public:
  enum class Phase : uint8_t { closed, opening, open };
  enum class Turn : uint8_t { none, hearing, waiting, done, failed };
  static constexpr std::size_t kQuestionSamples = 17 * 16000;
  static constexpr std::size_t kAnswerSamples = 10 * 24000;
  // Stop reading below this much room. The connection then holds the rest back.
  static constexpr std::size_t kReadRoom = 3 * 24000;
  static constexpr std::size_t kSendSamples = 1600; // 100 ms
  static constexpr std::size_t kMaxTranscript = 2000;
  using LookUp = std::function<std::optional<std::string>(const LiveCall&)>;

  // look_up may answer a call on the network task. Without a value, the owner does.
  LiveTalk(LiveLink& link, LiveDecoder& decoder, LookUp look_up = {})
      : link_(link), decoder_(decoder), look_up_(std::move(look_up)) {}
  LiveTalk(const LiveTalk&) = delete;
  LiveTalk& operator=(const LiveTalk&) = delete;
  ~LiveTalk() { wipe_text(); }

  // --- Owner task ---
  bool prepare() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return question_.open(kQuestionSamples) && answer_.open(kAnswerSamples);
  }
  // Does nothing while a connection is open or being opened.
  void open(std::string setup) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (setup.empty() || (phase_ != Phase::closed && !close_wanted_)) return;
    setup_ = std::move(setup);
    open_wanted_ = true;
  }
  // Half the data for a weak link, from the next connection on. The service refuses
  // a change within one. It understands both, tried on 2026-12-26.
  void prefer_small(bool wanted) {
    const std::lock_guard<std::mutex> lock(mutex_);
    small_wanted_ = wanted;
  }
  bool prefers_small() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return small_wanted_;
  }
  // Returns at once. The network task closes the connection.
  void close() {
    const std::lock_guard<std::mutex> lock(mutex_);
    open_wanted_ = false;
    if (phase_ != Phase::closed) close_wanted_ = true;
    end_turn(Turn::none);
  }
  // Whether the next question can use this connection, once it is up.
  bool usable() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return open_wanted_ || (phase_ != Phase::closed && !close_wanted_);
  }
  void begin_question(size_t lead_ms = 0) {
    const std::lock_guard<std::mutex> lock(mutex_);
    end_turn(Turn::hearing);
    lead_ms_ = lead_ms;
    lead_left_ = lead_ms * 16; // Samples at the ring's 16 kHz rate.
    if (!open_wanted_ && (phase_ == Phase::closed || close_wanted_)) turn_ = Turn::failed;
    start_wanted_ = true;
    resampler_.reset();
  }
  // The robot speaks first: a turn without a question. Call open() before.
  void begin_text(std::string_view words) {
    const std::lock_guard<std::mutex> lock(mutex_);
    end_turn(Turn::waiting);
    if (!open_wanted_ && (phase_ == Phase::closed || close_wanted_)) turn_ = Turn::failed;
    else text_ = livewire::text_turn(words);
  }
  // 24 kHz sound in blocks of 10 ms.
  void hear(std::span<const int16_t> pcm24k) {
    std::array<int16_t, 160> out{};
    ScopedPcmWipe clear{out};
    for (; pcm24k.size() >= 240; pcm24k = pcm24k.subspan(240)) {
      if (!resampler_.process(pcm24k.first(240), out)) return;
      const std::lock_guard<std::mutex> lock(mutex_);
      if (turn_ != Turn::hearing) return;
      if (!question_.push(out)) turn_ = Turn::failed; // Never send a question with a hole.
    }
  }
  void end_question() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (turn_ == Turn::hearing) turn_ = Turn::waiting;
    end_wanted_ = turn_ == Turn::waiting;
  }
  // Whole wireless question, already filtered to 16 kHz. The owner
  // checks the complete upload and durable charge before submission.
  // Publish the samples and both activity markers in a single step.
  bool submit_buffered(std::span<const int16_t> pcm16k) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (phase_ != Phase::open || close_wanted_ || (turn_ != Turn::none && turn_ != Turn::done) ||
        pcm16k.empty() || pcm16k.size() % 160 || pcm16k.size() > question_.space()) return false;
    end_turn(Turn::waiting);
    if (!question_.push(pcm16k)) {
      turn_ = Turn::failed;
      return false;
    }
    start_wanted_ = end_wanted_ = true;
    return true;
  }
  // The owner goes on after end_question(). The answer so far is forgotten, and
  // what was heard stays part of the question.
  void resume_question() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (turn_ != Turn::waiting && turn_ != Turn::done) return;
    if (!std::exchange(end_wanted_, false)) {
      start_wanted_ = true;
      if (turn_ == Turn::waiting) stale_ = true;
    }
    turn_ = Turn::hearing;
    resumed_ = true;
    answer_.clear();
    OpenTrace::dropped.fetch_add(static_cast<uint32_t>(calls_.size()));
    // Pending tools belonging to the abandoned response were never executed.
    // The corrected question may reuse those IDs.
    for (const auto& call : calls_) std::erase(seen_, call.id);
    calls_.clear();
    waiting_since_.reset();
    replies_.clear();
    wipe(said_);
    called_ = alive_ = false;
  }
  Turn turn() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return turn_;
  }
  Phase phase() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return phase_;
  }
  std::size_t buffered() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return answer_.count();
  }
  std::size_t read(std::span<int16_t> pcm24k) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return answer_.pop(pcm24k);
  }
  // Wait for the transcript, which is independent of tool arrival. Leave a
  // short grace period for trailing negation and cancellation on the wire.
  std::optional<LiveCall> take_call(uint64_t now_ms) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (calls_.empty()) return std::nullopt;
    const bool ending = calls_.front().name == "end_conversation";
    if (turn_ != Turn::waiting && !(ending && turn_ == Turn::done)) return std::nullopt;
    if (!waiting_since_) waiting_since_ = now_ms;
    if (!ending && now_ms - *waiting_since_ < (heard_.empty() ? 600U : 160U)) return std::nullopt;
    auto call = std::move(calls_.front());
    calls_.pop_front();
    if (calls_.empty()) waiting_since_.reset();
    return call;
  }
  void answer_call(const LiveCall& call, std::string_view result, std::span<const uint8_t> jpeg = {}) {
    const std::lock_guard<std::mutex> lock(mutex_);
    replies_.push_back(livewire::tool_response(call.id, call.name, result, jpeg));
  }
  // Whether the service has reacted to this question at all.
  bool alive() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return alive_;
  }
  // Messages since the question began, understood or not. For the report.
  // Whether the service answers at all but has heard no voice in this question.
  // It then never says anything about it.
  bool only_noise() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return messages_ > 0 && !voiced_ && !alive_ && heard_.empty();
  }
  unsigned messages() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return messages_;
  }
  // Whether a part of the finished question still waits for the network.
  bool sending() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return turn_ == Turn::waiting && (end_wanted_ || finishing_);
  }
  std::string heard() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return heard_;
  }
  std::string said() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return said_;
  }

  // --- Network task --- One step. False when there is nothing to do for now.
  bool work() {
    bool closing = false, opening = false;
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      // Keep the old connection unavailable during the blocking socket close.
      // An owner retry in that interval must enqueue the replacement setup.
      closing = close_wanted_;
      if (!closing) opening = phase_ == Phase::closed && std::exchange(open_wanted_, false);
      if (opening) phase_ = Phase::opening;
    }
    if (closing) return drop(false);
    if (opening) return connect();
    if (phase() == Phase::closed) return false;
    const auto sent = send_next();
    if (!sent) return drop(true);
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      if (answer_.space() < kReadRoom) return *sent;
    }
    const auto read = link_.read(message_, *sent ? 0 : kIdleWaitMs);
    if (read == LiveLink::Read::lost) return drop(true);
    if (read == LiveLink::Read::nothing) return true;
    return take_message() || drop(true);
  }

 private:
  static constexpr unsigned kIdleWaitMs = 20;

  bool connect() {
    std::string setup;
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      setup.swap(setup_);
      small_ = small_wanted_;
      last_sample_ = 0;
    }
    const bool ready = link_.open() && link_.send(setup);
    wipe(setup);
    return ready || drop(true);
  }

  // Empty when the link failed; otherwise whether something was sent.
  std::optional<bool> send_next() {
    std::array<int16_t, kSendSamples> pcm{};
    ScopedPcmWipe clear{pcm};
    std::size_t samples = 0;
    size_t completed_lead_ms = 0;
    std::string reply;
    bool start = false, end = false;
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      if (phase_ != Phase::open) return false; // The setup answer is still missing.
      if (!replies_.empty()) {
        reply = std::move(replies_.front());
        replies_.pop_front();
      } else if (!text_.empty()) {
        reply.swap(text_);
      } else if (turn_ == Turn::hearing || turn_ == Turn::waiting) {
        start = std::exchange(start_wanted_, false);
        if (!start && (question_.count() >= pcm.size() || end_wanted_)) samples = question_.pop(pcm);
        if (lead_left_ && samples) {
          lead_left_ -= std::min(lead_left_, samples);
          if (!lead_left_) completed_lead_ms = lead_ms_;
        }
        end = !start && end_wanted_ && question_.count() == 0;
        if (end) {
          end_wanted_ = false;
          finishing_ = true;
        }
      }
    }
    if (!reply.empty()) {
      const bool sent = link_.send(reply);
      wipe(reply);
      return sent ? std::optional<bool>(true) : std::nullopt;
    }
    if (start && !link_.send(livewire::kActivityStart)) return std::nullopt;
    if (samples) {
      if (small_) samples = halve(std::span(pcm).first(samples));
      livewire::audio_message(outgoing_, std::span(pcm).first(samples), small_);
      const bool sent = link_.send(outgoing_);
      wipe(outgoing_);
      wipe_pcm(pcm);
      if (!sent) return std::nullopt;
      if (completed_lead_ms) {
        OverTrace::lead_ms.store(static_cast<uint32_t>(completed_lead_ms));
        OverTrace::lead_count.fetch_add(1);
      }
    }
    if (end) {
      if (!link_.send(livewire::kActivityEnd)) return std::nullopt;
      const std::lock_guard<std::mutex> lock(mutex_);
      finishing_ = false;
    }
    return start || samples || end;
  }

  // In place, with a short low-pass filter.
  std::size_t halve(std::span<int16_t> pcm) {
    for (std::size_t i = 0; i + 1 < pcm.size(); i += 2) {
      const int next = pcm[i + 1];
      const int value = (last_sample_ + 2 * pcm[i] + next) / 4;
      last_sample_ = next;
      pcm[i / 2] = static_cast<int16_t>(value);
    }
    return pcm.size() / 2;
  }

  bool take_message() {
    LiveMessage news;
    pcm_.clear();
    const bool good = decoder_.decode(message_, news, pcm_);
    wipe_audio_bytes(message_);
    message_.clear();
    if (!good) {
      wipe_pcm(pcm_);
      return false;
    }
    // A slow look-up must not hold the lock.
    std::vector<std::optional<std::string>> found;
    for (const auto& call : news.calls) found.push_back(look_up_ ? look_up_(call) : std::nullopt);
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!news.setup_complete) ++messages_;
    voiced_ |= news.voice;
    if (news.setup_complete && phase_ == Phase::opening) phase_ = Phase::open;
    if (news.going_away) going_away_ = true;
    if (turn_ == Turn::waiting && !news.heard.empty()) stale_ = false;
    if (stale_ || turn_ != Turn::waiting) {
      // The end of an answer that the owner talked over. Words are still theirs.
      if (turn_ == Turn::hearing) hear_words(news.heard);
      if (news.turn_complete) stale_ = false;
    } else {
      for (const auto& id : news.cancelled) {
        std::erase_if(calls_, [&](const LiveCall& call) { return call.id == id; });
        if (std::ranges::find(seen_, id) == seen_.end()) {
          if (seen_.size() >= kMaxIds) return false;
          seen_.push_back(id);
        }
      }
      for (std::size_t i = 0; i < news.calls.size(); ++i) {
        auto& call = news.calls[i];
        if (std::ranges::find(seen_, call.id) != seen_.end()) continue;
        if (seen_.size() >= kMaxIds) return false;
        seen_.push_back(call.id);
        if (found[i]) replies_.push_back(livewire::tool_response(call.id, call.name, *found[i]));
        else calls_.push_back(std::move(call));
        OpenTrace::calls.fetch_add(1);
      }
      alive_ |= !news.heard.empty() || !news.said.empty() || !pcm_.empty() || !news.calls.empty() ||
                news.turn_complete;
      hear_words(news.heard);
      if (said_.size() + news.said.size() <= kMaxTranscript) said_ += news.said;
      if (!pcm_.empty() && !answer_.push(pcm_)) turn_ = Turn::failed;
      if (!news.calls.empty()) called_ = true;
      // After a function result the model speaks in one more turn.
      if (news.turn_complete && !std::exchange(called_, false) && turn_ == Turn::waiting) turn_ = Turn::done;
      if (turn_ == Turn::done && going_away_) close_wanted_ = true;
    }
    wipe_pcm(pcm_);
    return true;
  }

  bool drop(bool failed) {
    if (failed) {
      const std::lock_guard<std::mutex> lock(mutex_);
      close_wanted_ = true;
    }
    link_.close();
    const std::lock_guard<std::mutex> lock(mutex_);
    phase_ = Phase::closed;
    close_wanted_ = false;
    finishing_ = false;
    going_away_ = stale_ = false;
    replies_.clear();
    calls_.clear();
    // A question that waits for the next connection goes on.
    if (failed && !open_wanted_ && (turn_ == Turn::hearing || turn_ == Turn::waiting)) {
      if (lead_ms_) question_.clear();
      turn_ = Turn::failed;
    }
    return true;
  }

  void end_turn(Turn next) { // The caller holds the lock.
    lead_ms_ = lead_left_ = 0;
    turn_ = next;
    seen_.clear();
    waiting_since_.reset();
    question_.clear();
    answer_.clear();
    calls_.clear();
    text_.clear();
    wipe_text();
    start_wanted_ = end_wanted_ = called_ = alive_ = false;
    messages_ = 0;
    voiced_ = false;
  }
  void hear_words(const std::string& words) {
    if (!words.empty() && !calls_.empty()) waiting_since_.reset();
    if (heard_.size() + words.size() + 1 > kMaxTranscript || words.empty()) return;
    if (resumed_ && !heard_.empty()) heard_ += ' ';
    resumed_ = false;
    heard_ += words;
  }
  void wipe_text() {
    resumed_ = false;
    wipe(heard_);
    wipe(said_);
  }
  static void wipe(std::string& text) {
    wipe_audio_bytes({reinterpret_cast<uint8_t*>(text.data()), text.size()});
    text.clear();
  }

  LiveLink& link_;
  LiveDecoder& decoder_;
  LookUp look_up_;
  // Network task only.
  std::vector<uint8_t> message_;
  std::vector<int16_t> pcm_;
  std::string outgoing_;
  bool small_ = false;
  int last_sample_ = 0;
  // Owner task only.
  StreamingPcm24To16 resampler_;

  mutable std::mutex mutex_; // Everything below.
  static constexpr size_t kMaxIds = 16;
  std::vector<std::string> seen_;
  std::optional<uint64_t> waiting_since_;
  bool finishing_ = false;
  Phase phase_ = Phase::closed;
  Turn turn_ = Turn::none;
  std::string setup_, text_, heard_, said_;
  bool small_wanted_ = false;
  bool open_wanted_ = false, close_wanted_ = false;
  bool start_wanted_ = false, end_wanted_ = false, called_ = false, going_away_ = false, alive_ = false;
  // An answer was talked over, and its end has not arrived. A question goes on.
  bool stale_ = false, resumed_ = false;
  bool voiced_ = false;
  unsigned messages_ = 0;
  PcmRing question_, answer_;
  size_t lead_ms_ = 0, lead_left_ = 0;
  std::deque<LiveCall> calls_;
  std::deque<std::string> replies_;
};

} // namespace stackchan::standalone
