// SPDX-License-Identifier: MIT
// A few chunks of sound waiting for the recognizer, erased as soon as they are
// used. Holds the instant before a voice starts, so its first sound is not lost.
#pragma once

#include "audio_wipe.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <span>

namespace stackchan::standalone {

class SoundBacklog {
 public:
  static constexpr std::size_t kChunks = 32; // One second.
  SoundBacklog() = default;
  SoundBacklog(const SoundBacklog&) = delete;
  SoundBacklog& operator=(const SoundBacklog&) = delete;
  ~SoundBacklog() { close(); }

  bool open(std::size_t chunk_samples) {
    close();
    samples_.reset(new (std::nothrow) int16_t[kChunks * chunk_samples]);
    if (!samples_) return false;
    size_ = chunk_samples;
    return true;
  }
  void close() {
    keep(0);
    samples_.reset();
    size_ = 0;
  }
  // When full, the oldest sound gives way.
  void push(std::span<const int16_t> pcm) {
    if (!samples_ || pcm.size() != size_) return;
    if (count_ == kChunks) pop();
    const auto to = chunk((first_ + count_) % kChunks);
    std::copy(pcm.begin(), pcm.end(), to.begin());
    ++count_;
  }
  std::span<int16_t> front() { return count_ ? chunk(first_) : std::span<int16_t>{}; }
  void pop() {
    if (!count_) return;
    wipe_pcm(chunk(first_));
    first_ = (first_ + 1) % kChunks;
    --count_;
  }
  void keep(std::size_t newest) {
    while (count_ > newest) pop();
  }
  std::size_t size() const { return count_; }

 private:
  std::span<int16_t> chunk(std::size_t at) { return {samples_.get() + at * size_, size_}; }
  std::unique_ptr<int16_t[]> samples_;
  std::size_t size_ = 0, first_ = 0, count_ = 0;
};

} // namespace stackchan::standalone
