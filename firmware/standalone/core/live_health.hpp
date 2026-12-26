// SPDX-License-Identifier: MIT
// Owner task only. No wall clock, transcript, audio, location or network identifiers.
#pragma once
#include "persistent_store.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string_view>

namespace stackchan::standalone {

enum class LiveEnd : uint8_t { failed, finished, interrupted, truncated, silent, upload_timeout, reply_timeout, link_lost };

struct LiveResult {
  LiveEnd end = LiveEnd::failed;
  uint8_t signal = 0; // Absolute dBm, zero if unknown.
  uint8_t retry = 0;
  uint8_t rate = 16;
  uint16_t question = 0, upload = 0, reply = 0, played = 0, gaps = 0; // ms
};

// Never change rate inside an open WebSocket. Don't oscillate around the RSSI
// cutoff, and also react to a stalled connection with a seemingly good RSSI.
class LiveQuality {
 public:
  void signal(int dbm) {
    if (dbm >= 0) return;
    if (dbm <= -72) weak_ = true;
    else if (dbm >= -69) weak_ = false;
  }
  void observe(const LiveResult& row) {
    const bool stalled = row.end == LiveEnd::upload_timeout || row.end == LiveEnd::link_lost;
    if (stalled || row.upload >= 700) upload_hold_ = 3;
    else if (row.end == LiveEnd::finished && upload_hold_) --upload_hold_;
    if (stalled || row.end == LiveEnd::truncated || row.gaps >= 1000) reply_hold_ = 3;
    else if (row.end == LiveEnd::finished && row.gaps < 200 && reply_hold_) --reply_hold_;
  }
  bool small() const { return weak_ || upload_hold_; }
  bool brief() const { return weak_ || reply_hold_; }

 private:
  bool weak_ = false;
  unsigned upload_hold_ = 0, reply_hold_ = 0;
};

class LiveLog {
 public:
  static constexpr std::string_view key = "live_log";
  static constexpr std::size_t capacity = 12, width = 14, max_bytes = 4 + width * capacity + 4;
  static constexpr std::string_view request = "K151_LOG_V1?\n";
  void load(AtomicKv& store) {
    *this = {};
    const auto data = store.read(key, max_bytes);
    if (data.code == ReadCode::missing) return;
    const auto& b = data.bytes;
    if (data.code != ReadCode::found || b.size() < 8 || b.size() > max_bytes ||
        b[0] != 'J' || b[1] != 'L' || b[2] != 1 || b.size() != 8 + width * b[3] ||
        get32(b, b.size() - 4) != crc32(std::span(b).first(b.size() - 4))) {
      writable_ = false; // Preserve an unreadable or newer log. Continue in RAM.
      return;
    }
    for (size_t i = 4; i < b.size() - 4; i += width) {
      if (b[i] > static_cast<uint8_t>(LiveEnd::link_lost) || b[i + 1] > 127 || b[i + 2] > 3 ||
          (b[i + 3] != 8 && b[i + 3] != 16)) {
        count_ = 0;
        writable_ = false;
        return;
      }
      rows_[count_++] = {static_cast<LiveEnd>(b[i]), b[i + 1], b[i + 2], b[i + 3], get16(b, i + 4),
                         get16(b, i + 6), get16(b, i + 8), get16(b, i + 10), get16(b, i + 12)};
    }
  }
  void append(LiveResult row) {
    if (count_ == capacity) {
      std::shift_left(rows_.begin(), rows_.end(), 1);
      --count_;
    }
    rows_[count_++] = row;
    dirty_ = true;
  }
  void flush(AtomicKv& store) {
    if (!dirty_ || !writable_) return;
    std::vector<uint8_t> b{'J', 'L', 1, static_cast<uint8_t>(count_)};
    b.reserve(max_bytes);
    for (size_t i = 0; i < count_; ++i) {
      const auto& r = rows_[i];
      b.insert(b.end(), {static_cast<uint8_t>(r.end), r.signal, r.retry, r.rate});
      for (auto value : {r.question, r.upload, r.reply, r.played, r.gaps}) put16(b, value);
    }
    put32(b, crc32(b));
    bool ok = store.commit(key, b);
    if (ok) {
      const auto check = store.read(key, max_bytes);
      ok = check.code == ReadCode::found && check.bytes == b;
    }
    dirty_ = !ok;
    writable_ = ok; // No repeated writes after an unknown result.
  }
  bool feed(char ch) {
    if (ch == '\n') {
      const bool match = matched_ + 1 == request.size();
      matched_ = 0;
      return match;
    }
    if (matched_ < request.size())
      matched_ = ch == request[matched_] ? matched_ + 1 : request.size();
    return false;
  }
  size_t format(std::span<char> out) const {
    size_t used = 0;
    const auto add = [&](const char* fmt, auto... args) {
      if (used >= out.size()) return false;
      const int n = std::snprintf(out.data() + used, out.size() - used, fmt, unsigned(args)...);
      if (n <= 0 || size_t(n) >= out.size() - used) return false;
      used += size_t(n);
      return true;
    };
    if (!add("\nK151_LOG_V1 %u %u", count_, writable_ ? (dirty_ ? 1 : 0) : 2)) return 0;
    for (size_t i = 0; i < count_; ++i) {
      const auto& r = rows_[i];
      if (!add(" %u %u %u %u %u %u %u %u %u", r.end, r.signal, r.retry, r.rate, r.question,
               r.upload, r.reply, r.played, r.gaps)) return 0;
    }
    if (used >= out.size()) return 0;
    out[used++] = '\n';
    return used;
  }
 private:
  std::array<LiveResult, capacity> rows_{};
  size_t count_ = 0, matched_ = 0;
  bool dirty_ = false, writable_ = true;
};

// RunReport and K151VoiceRuntime run on the same owner task. No store pointer
// escapes the runtime. Only the installed Live mode exposes this USB record.
inline LiveLog live_log;
inline bool live_log_ready = false;

} // namespace stackchan::standalone
