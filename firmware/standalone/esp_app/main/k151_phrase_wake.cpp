// SPDX-License-Identifier: MIT
#include "k151_phrase_wake.hpp"

#include "robot_name.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <esp_memory_utils.h>
#include <esp_mn_models.h>
#include <esp_mn_speech_commands.h>
#include <psa/crypto.h>
#include <utility>

// The library turns spelled words into sounds with a 610 KB English dictionary,
// which does not fit next to the model. Only sounds are given here, so that
// path never runs and this definition keeps the dictionary out of the image.
extern "C" char* flite_g2p(const char*, int);
extern "C" char* flite_g2p(const char*, int) { return nullptr; }

namespace stackchan::standalone {
namespace {
constexpr char kModel[] = "mn7_en";
char kPhraseFolder[] = "fst";
constexpr std::size_t kPackBytes = 2753755;
constexpr std::array<uint8_t, 32> kPackSha256{
    0x76, 0x7f, 0x03, 0xc2, 0x78, 0x4e, 0x1c, 0x88, 0x3f, 0xc1, 0x2a, 0xa5, 0xdd, 0xf8, 0x89, 0x59,
    0x25, 0x46, 0x13, 0xb5, 0x26, 0x2d, 0x5f, 0x04, 0xae, 0x00, 0x4f, 0x49, 0x31, 0x00, 0x41, 0xf8};
// The recognizer starts over after this long without a match.
constexpr int kWindowMs = 6000;
bool is_name(int id, float score) { // Phrases are numbered from 1.
  return id >= 1 && id <= static_cast<int>(kNameSounds.size()) &&
         score >= kNameSounds[static_cast<std::size_t>(id - 1)].least;
}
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
  // Without its second folder, "fst", the library's create() follows a null pointer.
  if (!models_ || models_->num != 2 || esp_srmodel_exists(models_, kPhraseFolder) < 0) return false;
  char* name = esp_srmodel_filter(models_, ESP_MN_PREFIX, ESP_MN_ENGLISH);
  if (!name || std::strcmp(name, kModel) != 0) return false;
  iface_ = esp_mn_handle_from_name(name);
  if (!iface_) return false;
  data_ = iface_->create(name, kWindowMs);
  if (!data_) return false;
  const int chunk = iface_->get_samp_chunksize(data_);
  if (iface_->get_samp_rate(data_) != 16000 || chunk < 160 || chunk > 2048) return false;
  format_ = {16000, static_cast<std::size_t>(chunk), 1, 16};
  if (!backlog_.open(format_.chunk_samples)) return false;
  chunk_.assign(format_.chunk_samples, 0);
  phrases_ = esp_mn_commands_alloc(iface_, data_) == ESP_OK;
  if (!phrases_) return false;
  int id = 0;
  for (const auto& sound : kNameSounds)
    if (esp_mn_commands_phoneme_add(++id, sound.label, sound.phonemes) != ESP_OK) return false;
  if (esp_mn_commands_update() != nullptr) return false; // A list of refused phrases.
  // Returns the logarithm of the threshold, not a result code.
  (void)iface_->set_det_threshold(data_, kNameThreshold);
  return task_.start([](void* self) { return static_cast<K151PhraseWakePort*>(self)->work(); }, this);
}

bool K151PhraseWakePort::ready() const { return data_ && !faulted_; }

NativeWakeResult K151PhraseWakePort::detect(std::span<int16_t> pcm) {
  if (!ready()) return NativeWakeResult::error;
  if (pcm.size() != format_.chunk_samples) {
    fault();
    return NativeWakeResult::error;
  }
  {
    const std::lock_guard<std::mutex> lock(sound_mutex_);
    const auto step = gate_.next(pcm);
    backlog_.push(pcm);
    listening_ = step == SpeechGate::Step::listen;
    // Every call then starts in a fresh window, and never across its end.
    if (step == SpeechGate::Step::rest_begins) start_afresh_ = true;
    if (!listening_) backlog_.keep(gate_.prefix_chunks());
  }
  task_.wake();
  return found_.exchange(false) ? NativeWakeResult::detected : NativeWakeResult::none;
}

uint64_t K151PhraseWakePort::loud_ms() const {
  return uint64_t{gate_.loud_chunks()} * format_.chunk_samples / 16; // 16 kHz, checked in open().
}

bool K151PhraseWakePort::work() {
  const std::lock_guard<std::mutex> model(model_mutex_);
  bool afresh = false;
  {
    const std::lock_guard<std::mutex> lock(sound_mutex_);
    afresh = std::exchange(start_afresh_, false);
    if (!afresh) {
      if (!listening_ || backlog_.size() == 0) return false;
      const auto next = backlog_.front();
      std::copy(next.begin(), next.end(), chunk_.begin());
      backlog_.pop();
    }
  }
  if (afresh) {
    iface_->clean(data_);
    return true;
  }
  const auto state = iface_->detect(data_, chunk_.data());
  wipe_pcm(chunk_);
  if (state == ESP_MN_STATE_DETECTING) return true;
  const auto* found = state == ESP_MN_STATE_DETECTED ? iface_->get_results(data_) : nullptr;
  bool named = false;
  if (found && found->num > 0) {
    named = is_name(found->command_id[0], found->prob[0]);
    NameScores::note(named, found->prob[0]);
  }
  iface_->clean(data_);
  if (named) {
    forget_sound();
    found_.store(true);
  }
  return true;
}

void K151PhraseWakePort::forget_sound() {
  const std::lock_guard<std::mutex> lock(sound_mutex_);
  backlog_.keep(0);
  gate_.wake();
  listening_ = start_afresh_ = false;
}

bool K151PhraseWakePort::reset() {
  if (!ready()) return false;
  if (!allowed()) {
    fault();
    return false;
  }
  const std::lock_guard<std::mutex> model(model_mutex_);
  iface_->clean(data_);
  forget_sound();
  found_.store(false);
  return true;
}

void K151PhraseWakePort::fault() {
  faulted_ = true;
  close();
}

void K151PhraseWakePort::close() {
  // A step that never ends still uses the model. Leave everything to the restart.
  if (!task_.stop()) return;
  if (phrases_) (void)esp_mn_commands_free();
  phrases_ = false;
  if (data_) iface_->destroy(data_);
  data_ = nullptr;
  iface_ = nullptr;
  if (models_) srmodel_host_deinit(models_);
  models_ = nullptr;
  backlog_.close();
  format_ = {};
}

} // namespace stackchan::standalone
