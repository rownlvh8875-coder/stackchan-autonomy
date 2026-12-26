// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstdint>
#include <driver/i2c_master.h>
#ifdef STACKCHAN_K151_AEC_REFERENCE_PROBE
#include <array>
#include <optional>
#endif

namespace stackchan::standalone {

class K151LcdPanel;
class K151PanelProbe;
class K151SpeakerStopProbe;
class K151VoiceBootstrap;

#ifdef STACKCHAN_K151_AEC_REFERENCE_PROBE
struct K151AecStopSource {
  bool gpio_low;
  std::optional<uint32_t> sample_age_us;
  std::optional<uint8_t> contacts;
  std::optional<std::array<uint8_t, 2>> masks;
  std::optional<std::array<uint8_t, 2>> inputs;
};
#endif

// One display STOP source per boot. Call arm/disarm from the board owner task.
// Before arming, finish local touch input and release any panel contact. The
// bound panel acknowledges the final UI release before handoff. While armed, only
// this STOP source owns the expander interrupt masks and no task reads the
// registers that acknowledge the display or expander interrupts.
class K151DisplayStop final {
 public:
  static const std::atomic_bool& flag();
  // A touch was sampled. Unlike flag(), normal cleanup never sets this.
  static bool pressed();

 private:
  friend class K151VoiceBootstrap;
  friend class K151PanelProbe;
  friend class K151SpeakerStopProbe;
#ifdef STACKCHAN_K151_SPEAKER_STOP_PROBE
  static int64_t observed_at_us();
#endif
#ifdef STACKCHAN_K151_AEC_REFERENCE_PROBE
  // Only after confirmed speaker shutdown, before returning the panel route.
  static std::optional<K151AecStopSource> observe_aec_source(const K151LcdPanel& panel);
#endif
  enum class ArmResult { unavailable, armed, owned_unarmed };
  static ArmResult arm(i2c_master_bus_handle_t board_bus, K151LcdPanel& panel);
  static bool disarm();
};

} // namespace stackchan::standalone
