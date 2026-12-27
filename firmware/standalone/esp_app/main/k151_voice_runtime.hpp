// SPDX-License-Identifier: MIT
#pragma once

#include "guarded_voice_speaker.hpp"
#include "k151_live_conversation.hpp"
#include "k151_mic_reader.hpp"
#include "k151_pcm_speaker_sink.hpp"
#include "k151_voice_api_adapter.hpp"
#include "k151_voice_status.hpp"
#include "k151_phrase_wake.hpp"
#include "native_voice_loop.hpp"
#include "talk_first.hpp"
#include <memory>
#include <optional>
#include <vector>

namespace stackchan::standalone {

// One owner task takes over a locally provisioned Wi-Fi/time port and owns
// the codec and AudioGuard. The physical STOP producer is independent.
// The ledger, network, flags and existing I2C1 board bus outlive this object.
// Only the board owner task may access devices on that bus.
class K151VoiceRuntime final {
 public:
  K151VoiceRuntime(PersistentGuard& ledger, K151WifiTimePort& network,
                   const std::atomic_bool& local_owner, const std::atomic_bool& paid_consent,
                   const std::atomic_bool& budget_writes, const std::atomic_bool& stop,
                   K151AudioBoardEvidence evidence, i2c_master_bus_handle_t board_bus,
                   std::function<bool(K151VoiceStatus)> show_status = {});
  K151VoiceRuntime(const K151VoiceRuntime&) = delete;
  K151VoiceRuntime& operator=(const K151VoiceRuntime&) = delete;
  ~K151VoiceRuntime();

  // The board owner calls this only after independent local paid consent.
  // Supply the model pack in read-only app flash, with static storage duration.
  // Start adopts the active network on success. Poll pumps association/time
  // before opening audio and must continue through listening and cooldown.
  // A rejected start leaves the network with its original owner.
  bool start(VoiceModelConfig models, std::span<const uint8_t> model_pack);
  // Call before start, after NVS and the budget are ready. The store must
  // outlive this object. Paid trials keep the single-question behavior.
  bool enable_agent(AtomicKv& notes, bool follow_up = false);
  NativeVoiceStep poll();
  uint32_t budget_wait_seconds() const { return loop_.budget_wait_seconds(); }
  RobotFace face() const { return api_.face(); }
  std::optional<K151VoiceStatus> last_status() const { return last_status_; }
  bool finish_trial();
  void stop(unsigned line = __builtin_LINE());
  bool board_release_verified() const {
    return (phase_ == Phase::cold || phase_ == Phase::stopped) && !codec_.cleanup_unverified();
  }
  static const char* compiled_link_marker();

 private:
  enum class Phase { cold, waiting_network, operating, stopped };
  bool authorized() const;
  bool admission_ready() const;
  bool live_ready() const;
  bool publish_status(K151VoiceStatus status) const;
  bool start_voice();
  bool release_ports();
  bool start_live();
  std::vector<uint8_t> look();
  bool heap_ready() const;
  bool psram_ready() const;

  PersistentGuard& ledger_;
  K151WifiTimePort& network_;
  const std::atomic_bool& owner_;
  const std::atomic_bool& consent_;
  const std::atomic_bool& budget_writes_;
  const std::atomic_bool& stop_;
  const K151AudioBoardEvidence evidence_;
  const i2c_master_bus_handle_t board_bus_;
  std::function<bool(K151VoiceStatus)> show_status_;
  mutable std::optional<K151VoiceStatus> last_status_;
#ifdef STACKCHAN_K151_DIRECT_LEAD
  InterruptionLead lead_;
#endif
  K151CodecPort codec_;
  AudioGuard audio_;
  std::atomic_bool busy_{false};
  Session session_;
  K151PhraseWakePort model_;
  K151MicReader mic_;
  K151PcmSpeakerSink sink_;
  GuardedVoiceSpeaker speaker_;
  K151VoiceApiAdapter api_;
  VoiceDialogEntry dialog_;
  MicFrameBridge bridge_;
  VoiceTurnCoordinator turn_;
  NativeWakeController wake_;
  NativeVoiceLoop loop_;
  TalkFirst talk_first_;
  AtomicKv* log_store_ = nullptr;
  std::unique_ptr<K151LiveConversation> live_; // Only when the settings choose it.
  VoiceModelConfig models_;
  std::span<const uint8_t> model_pack_;
  bool follow_up_open_ = false;
  Phase phase_ = Phase::cold;
};

} // namespace stackchan::standalone
