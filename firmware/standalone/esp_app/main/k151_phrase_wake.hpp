// SPDX-License-Identifier: MIT
#pragma once

#include "native_wake_port.hpp"
#include "k151_wake_task.hpp"
#include "sound_backlog.hpp"
#include "speech_gate.hpp"

#include <atomic>
#include <cstdint>
#include <esp_mn_iface.h>
#include <model_path.h>
#include <mutex>
#include <span>
#include <vector>

namespace stackchan::standalone {

// Listens for the robot's name with the pinned ESP-SR phrase recognizer. The
// built-in wake words did not hear a Korean pronunciation. This one takes the
// sounds of the name (robot_name.hpp) and stays on the device like they do.
class K151PhraseWakePort final : public NativeWakePort {
 public:
  K151PhraseWakePort() = default;
  K151PhraseWakePort(const K151PhraseWakePort&) = delete;
  K151PhraseWakePort& operator=(const K151PhraseWakePort&) = delete;
  ~K151PhraseWakePort() override { close(); }

  // One attempt with the read-only pack in the app image. Both flags must
  // outlive this object.
  bool prepare_embedded(const std::atomic_bool& owner, const std::atomic_bool& stop,
                        std::span<const uint8_t> pack);
  bool ready() const override;
  NativeWakeFormat format() const override { return ready() ? format_ : NativeWakeFormat{}; }
  // Hands over one chunk and returns at once. A name found in earlier chunks is
  // reported here, once.
  NativeWakeResult detect(std::span<int16_t> pcm) override;
  bool reset() override;
  void close();
  // Owner task. How long it has been loud nearby since power-on.
  uint64_t loud_ms() const;

 private:
  bool allowed() const { return owner_ && owner_->load() && !stop_->load(); }
  bool open(const void* pack);
  void fault();
  bool work(); // One step of the recognizer, on its own task.
  void forget_sound();

  static constexpr std::size_t kBeforeSpeech = 4; // 128 ms.

  const std::atomic_bool* owner_ = nullptr;
  const std::atomic_bool* stop_ = nullptr;
  srmodel_list_t* models_ = nullptr;
  esp_mn_iface_t* iface_ = nullptr;
  model_iface_data_t* data_ = nullptr;
  NativeWakeFormat format_{};
  std::vector<int16_t> chunk_; // Only for work().
  // Locked in this order. The second one is never held during recognition.
  std::mutex model_mutex_, sound_mutex_;
  SpeechGate gate_;
  SoundBacklog backlog_;
  bool listening_ = false, start_afresh_ = false;
  std::atomic_bool found_{false};
  K151WakeTask task_;
  bool attempted_ = false;
  bool phrases_ = false;
  bool faulted_ = false;
};

} // namespace stackchan::standalone
