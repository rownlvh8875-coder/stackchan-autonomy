// SPDX-License-Identifier: MIT
// Bounded in-memory audio exchange. No filesystem, device control or owner context.
#pragma once
#include "lan_diag.hpp"
#include "lan_over.hpp"
#include "live_talk.hpp"
#include "live_usage.hpp"

namespace stackchan::standalone::lan::voice {
inline constexpr uint16_t tcp_port = 45152;
inline constexpr size_t max_frame = 4096, max_question = 24000 * 8, max_answer = 24000 * 19;
enum class Error : uint8_t { ok, busy, limit, input, offline, short_answer, resources };
inline constexpr size_t max_turns = 20;
inline constexpr uint64_t ready_timeout_ms = 8000;
inline constexpr uint64_t series_spacing_ms(size_t turns) {
  // Leave headroom for the second-resolution rolling ledger. The ledger
  // always authorizes each charge separately, including other recent uses.
  return turns > LiveUsage::kPerMinute ? 60000 / LiveUsage::kPerMinute + 200 : 0;
}
inline constexpr uint64_t series_deadline_ms(size_t turns) {
  return turns <= 8 ? 120000 : 240000;
}

// Only forward a question on a usable session with acknowledged setup.
// No unanswered wake-up prompts or audio are used to prime the service.
template<class Clock, class Pause, class Allowed, class Usable, class Open>
bool wait_ready(uint64_t earliest, Clock now, Pause pause, Allowed allowed, Usable usable, Open open) {
  const uint64_t deadline = now() + ready_timeout_ms;
  while (now() < deadline && allowed() && usable()) {
    if (now() >= earliest && open()) return true;
    pause();
  }
  return false;
}

inline void put(uint8_t* dst, uint32_t value) {
  for (int i = 3; i >= 0; --i, value >>= 8) dst[i] = uint8_t(value);
}
struct Request {
  bool echo = false, synthesizing = false, interrupt = false, whole_synthetic = false;
  unsigned scenario = 0;
  size_t samples = 0, turns = 1;
  bool parse(std::span<const uint8_t> data, int64_t now) {
    if (data.size() != 9 || (data[0] != 'E' && data[0] != 'Q' && data[0] != 'S' &&
                             data[0] != 'B' && data[0] != 'I' && data[0] != 'F')) return false;
    const int64_t age = now - get32(data.data()+1);
    if (now <= 0 || age < -12 || age > 12) return false;
    echo = data[0] == 'E';
    // Opt-in per authenticated request. Never upgrade legacy I requests.
    whole_synthetic = data[0] == 'F';
    interrupt = data[0] == 'I' || whole_synthetic;
    scenario = interrupt ? get32(data.data()+5) : 0;
    if (interrupt) {
      synthesizing = false;
      samples = 0;
      turns = 1;
      return scenario <= 5 && (!whole_synthetic || scenario != 0) && sound_window(now);
    }
    // S requests overlap local synthesis with opening a new isolated connection.
    // A single authenticated 4-byte length follows the ready acknowledgement.
    // B is an explicit series on this one authenticated channel. Each turn
    // still needs its own length, complete PCM, readiness and durable charge.
    turns = data[0] == 'B' ? get32(data.data()+5) : 1;
    if (data[0] == 'B' && (turns < 2 || turns > max_turns)) return false;
    synthesizing = data[0] == 'S' || data[0] == 'B';
    samples = data[0] == 'B' ? 0 : get32(data.data()+5);
    return synthesizing ? samples == 0 : valid_length(samples);
  }
  bool length(std::span<const uint8_t> data) {
    if (!synthesizing || samples || data.size() != 4 || !valid_length(get32(data.data()))) return false;
    samples = get32(data.data());
    return true;
  }
  static bool valid_length(size_t count) {
    return count >= 2400 && count <= max_question && count % 240 == 0;
  }
};

// Owner task only. Convert complete 10 ms blocks during authenticated
// upload. Output grows more slowly than input and never reaches the next
// unread block. The caller wipes the entire allocation on every exit.
class QuestionUpload {
 public:
  explicit QuestionUpload(std::span<int16_t> storage) : pcm_(storage) {}
  bool advance(size_t received) {
    if (received < received_ || received > pcm_.size() || !Request::valid_length(pcm_.size())) return false;
    received_ = received;
    std::array<int16_t, 160> out{};
    ScopedPcmWipe clear{out};
    while (read_ + 240 <= received) {
      const auto block = pcm_.subspan(read_, 240);
      if (!audible_)
        audible_ = std::any_of(block.begin(), block.end(), [](int16_t v){ return v > 64 || v < -64; });
      if (!filter_.process(block, out)) return false;
      std::copy(out.begin(), out.end(), pcm_.begin() + written_);
      written_ += out.size();
      read_ += block.size();
    }
    if (read_ == pcm_.size()) filter_.reset();
    return true;
  }
  std::span<const int16_t> ready() const {
    return pcm_.first(audible_ && read_ == pcm_.size() ? written_ : 0);
  }

 private:
  std::span<int16_t> pcm_;
  StreamingPcm24To16 filter_;
  size_t received_ = 0, read_ = 0, written_ = 0;
  bool audible_ = false;
};

inline std::string isolated_setup(std::string_view model) {
  return livewire::setup(model, "Puck",
      std::string("너는 자비스야. 들은 질문에 정확하고 친근하게 한국어 한두 문장으로 짧게 대답해. "
                  "기기를 조작하거나 메모를 변경할 수 없어. 동작을 했다고 말하지 마.\n") +
      livewire::kDayUnits, {});
}

// Drain the answer while it arrives. Finish only after turnComplete AND the last
// buffered sample. Never retry a charge or send a partial answer as a success.
template<class Talk, class Sink, class Clock, class Pause, class Allowed>
Error answer(Talk& talk, Sink& sink, uint64_t start, Clock now, Pause pause, Allowed allowed) {
  using Turn = LiveTalk::Turn;
  size_t total = 0;
  uint32_t first = 0;
  for (;;) {
    const auto elapsed = now() - start;
    if (!allowed() || elapsed > 41000 || (!total && elapsed > 23000)) return Error::offline;
    const auto state = talk.turn();
    if (state != Turn::waiting && state != Turn::done) return Error::offline;
    // The current state is read before buffered() so a final concurrent push cannot be missed.
    if (talk.buffered()) {
      auto block = sink.block();
      const auto n = talk.read(block);
      if (!n || n > max_answer - total) return Error::short_answer;
      if (!total) first = static_cast<uint32_t>(elapsed);
      if (!sink.audio(block.first(n))) return Error::offline;
      total += n;
    } else if (state == Turn::done) {
      if (total < 2400) return Error::short_answer;
      auto heard = talk.heard(), said = talk.said();
      const bool ok = sink.finish(total, first, heard, said);
      for (auto* text : {&heard, &said})
        wipe_audio_bytes({reinterpret_cast<uint8_t*>(text->data()), text->size()});
      return ok ? Error::ok : Error::offline;
    } else pause();
  }
}
} // namespace stackchan::standalone::lan::voice
