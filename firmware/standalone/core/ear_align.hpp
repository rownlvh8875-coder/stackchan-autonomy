// SPDX-License-Identifier: MIT
// Where a microphone block lies in what the loudspeaker plays. Both run from one
// clock, but the microphone starts at a random moment. The echo filter needs the
// same place in every answer, to about one sample. Interrupts come a little late
// now and then, so the middle one of several blocks decides.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace stackchan::standalone {

class EarAlign final {
 public:
  static constexpr uint32_t kBlock = 240, kBlocks = 9, kRate = 24000;
  void begin() { count_ = 0; }
  bool ready() const { return count_ == kBlocks; }
  // Microphone block `number` ended `after_us` after the end of the loudspeaker's
  // block `sent` - 1.
  void note(uint32_t number, uint32_t sent, uint32_t after_us) {
    if (ready()) return;
    const uint32_t samples = (std::min<uint32_t>(after_us, 100'000) * (kRate / 1000) + 500) / 1000;
    starts_[count_++] = static_cast<int32_t>(sent * kBlock + samples - number * kBlock);
    if (ready()) std::nth_element(starts_.begin(), starts_.begin() + kBlocks / 2, starts_.end());
  }
  // The end of that block, in samples that were played before it.
  uint32_t end(uint32_t number) const {
    return static_cast<uint32_t>(starts_[kBlocks / 2]) + number * kBlock;
  }

 private:
  std::array<int32_t, kBlocks> starts_{};
  std::size_t count_ = 0;
};

} // namespace stackchan::standalone
