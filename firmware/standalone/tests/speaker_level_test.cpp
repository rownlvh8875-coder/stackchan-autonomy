// The owner's loudness steps through the pinned SDK's own volume arithmetic.
#include "speaker_level.hpp"

extern "C" {
#include "esp_codec_dev_vol.h"
}
#include <cassert>

using namespace stackchan::standalone;

static int attenuation_code(int volume) {
  // esp_codec_dev 1.6.2 maps 0..100 to -50..0 dB; aw88298.c subtracts the hardware gain.
  esp_codec_dev_hw_gain_t gain{};
  gain.pa_voltage = 5.0F;
  gain.codec_dac_voltage = 3.3F;
  gain.pa_gain = 1;
  esp_codec_dev_vol_range_t range{};
  range.min_vol.vol = 0xC0;
  range.min_vol.db_value = -96;
  range.max_vol.vol = 0;
  range.max_vol.db_value = 0;
  return esp_codec_dev_vol_calc_reg(&range, static_cast<float>(volume) / 2 - 50 -
                                                esp_codec_dev_col_calc_hw_gain(&gain));
}

int main() {
  int previous = attenuation_code(speaker::kBenchVolume);
  assert(previous >= 0x50 && previous <= 0x60);
  for (unsigned level = speaker::kMinLevel; level <= speaker::kMaxLevel; ++level) {
    const int code = attenuation_code(speaker::driver_volume(static_cast<uint8_t>(level)));
    assert(code < previous && code >= 0x04); // Louder, but never past the codec control's limit.
    previous = code;
  }
  // The default is within 1 dB of the factory firmware's 70 of 100.
  assert(attenuation_code(70) - attenuation_code(speaker::driver_volume(speaker::kDefaultLevel)) <= 2);
  assert(!speaker::valid(0) && !speaker::valid(11));
}
