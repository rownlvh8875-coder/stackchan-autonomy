// SPDX-License-Identifier: MIT
#include "k151_phrase_wake.hpp"

#include "robot_name.hpp"

#include <array>
#include <cstring>
#include <esp_memory_utils.h>
#include <esp_mn_models.h>
#include <esp_mn_speech_commands.h>
#include <psa/crypto.h>

// The library turns spelled words into sounds with a 610 KB English dictionary,
// which does not fit next to the model. Only sounds are given here, so that
// path never runs and this definition keeps the dictionary out of the image.
extern "C" char* flite_g2p(const char*, int);
extern "C" char* flite_g2p(const char*, int) { return nullptr; }

namespace stackchan::standalone {
namespace {
constexpr char kModel[] = "mn7_en";
constexpr std::size_t kPackBytes = 2751329;
constexpr std::array<uint8_t, 32> kPackSha256{
    0x67, 0x55, 0xb8, 0xf2, 0x85, 0x44, 0x88, 0xe4, 0x29, 0xd0, 0xca, 0x54, 0x2a, 0x47, 0xd5, 0x60,
    0x63, 0xe6, 0x4b, 0x86, 0x25, 0x59, 0x96, 0xf0, 0xc0, 0xce, 0x3f, 0x6a, 0xcf, 0x6e, 0xc6, 0x6d};
// The recognizer starts over after this long without a match.
constexpr int kWindowMs = 6000;
}

bool K151PhraseWakePort::prepare_embedded(const std::atomic_bool& owner, const std::atomic_bool& stop,
                                          std::span<const uint8_t> pack) {
  if (attempted_ || !owner.load() || stop.load()) return false;
  attempted_ = true;
  owner_ = &owner;
  stop_ = &stop;
  // The library's loader has no length check. Give it only the pinned bytes.
  if (pack.size() != kPackBytes || !esp_ptr_in_drom(pack.data()) ||
      !esp_ptr_in_drom(pack.data() + pack.size() - 1)) return false;
  std::array<uint8_t, 32> digest{};
  std::size_t produced = 0;
  if (psa_crypto_init() != PSA_SUCCESS ||
      psa_hash_compute(PSA_ALG_SHA_256, pack.data(), pack.size(), digest.data(), digest.size(), &produced) !=
          PSA_SUCCESS ||
      produced != digest.size() || digest != kPackSha256 || !allowed()) return false;
  if (open(pack.data()) && allowed()) return true;
  fault();
  return false;
}

bool K151PhraseWakePort::open(const void* pack) {
  // The library keeps one global model list. Never take over someone else's.
  if (get_static_srmodels()) return false;
  models_ = srmodel_load(pack);
  if (!models_ || models_->num != 1) return false;
  char* name = esp_srmodel_filter(models_, ESP_MN_PREFIX, ESP_MN_ENGLISH);
  if (!name || std::strcmp(name, kModel) != 0) return false;
  iface_ = esp_mn_handle_from_name(name);
  if (!iface_) return false;
  data_ = iface_->create(name, kWindowMs);
  if (!data_) return false;
  const int chunk = iface_->get_samp_chunksize(data_);
  if (iface_->get_samp_rate(data_) != 16000 || chunk < 160 || chunk > 2048) return false;
  format_ = {16000, static_cast<std::size_t>(chunk), 1, 16};
  phrases_ = esp_mn_commands_alloc(iface_, data_) == ESP_OK;
  if (!phrases_) return false;
  int id = 0;
  for (const auto& sound : kNameSounds)
    if (esp_mn_commands_phoneme_add(++id, sound.label, sound.phonemes) != ESP_OK) return false;
  if (esp_mn_commands_update() != nullptr) return false; // A list of refused phrases.
  return iface_->set_det_threshold(data_, kNameThreshold) >= 0;
}

bool K151PhraseWakePort::ready() const { return data_ && !faulted_; }

NativeWakeResult K151PhraseWakePort::detect(std::span<int16_t> pcm) {
  if (!ready()) return NativeWakeResult::error;
  if (pcm.size() != format_.chunk_samples) {
    fault();
    return NativeWakeResult::error;
  }
  const auto state = iface_->detect(data_, pcm.data());
  if (state == ESP_MN_STATE_DETECTING) return NativeWakeResult::none;
  const auto* found = state == ESP_MN_STATE_DETECTED ? iface_->get_results(data_) : nullptr;
  const bool named = found && found->num > 0;
  iface_->clean(data_);
  return named ? NativeWakeResult::detected : NativeWakeResult::none;
}

bool K151PhraseWakePort::reset() {
  if (!ready()) return false;
  if (!allowed()) {
    fault();
    return false;
  }
  iface_->clean(data_);
  return true;
}

void K151PhraseWakePort::fault() {
  faulted_ = true;
  close();
}

void K151PhraseWakePort::close() {
  if (phrases_) (void)esp_mn_commands_free();
  phrases_ = false;
  if (data_) iface_->destroy(data_);
  data_ = nullptr;
  iface_ = nullptr;
  if (models_) srmodel_host_deinit(models_);
  models_ = nullptr;
  format_ = {};
}

} // namespace stackchan::standalone
