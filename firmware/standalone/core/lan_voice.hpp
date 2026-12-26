// SPDX-License-Identifier: MIT
// Bounded in-memory audio exchange. No filesystem, device control or owner context.
#pragma once
#include "lan_diag.hpp"
#include "live_talk.hpp"

namespace stackchan::standalone::lan::voice {
inline constexpr uint16_t tcp_port = 45152;
inline constexpr size_t max_frame = 4096, max_question = 24000 * 8, max_answer = 24000 * 19;
enum class Error : uint8_t { ok, busy, limit, input, offline, short_answer, resources };

inline void put(uint8_t* dst, uint32_t value) {
  for (int i = 3; i >= 0; --i, value >>= 8) dst[i] = uint8_t(value);
}
struct Request {
  bool echo = false;
  size_t samples = 0;
  bool parse(std::span<const uint8_t> data, int64_t now) {
    if (data.size() != 9 || (data[0] != 'E' && data[0] != 'Q')) return false;
    const int64_t age = now - get32(data.data()+1);
    if (now <= 0 || age < -12 || age > 12) return false;
    echo = data[0] == 'E';
    samples = get32(data.data()+5);
    return samples >= 2400 && samples <= max_question && samples % 240 == 0;
  }
};

inline std::string isolated_setup(std::string_view model) {
  return livewire::setup(model, "Puck",
      "너는 자비스야. 들은 질문에 정확하고 친근하게 한국어 한두 문장으로 짧게 대답해. "
      "기기를 조작하거나 메모를 변경할 수 없어. 동작을 했다고 말하지 마.", {});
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
