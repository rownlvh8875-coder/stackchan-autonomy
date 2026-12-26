// SPDX-License-Identifier: MIT
#include "k151_owner_code.hpp"
#include "k151_owner_credential_cipher.hpp"
#include "pbkdf2_sha256.hpp"

#include <bootloader_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sdkconfig.h>
#include <sha/sha_core.h>
#include <utility>

namespace stackchan::standalone {
namespace {
constexpr uint64_t kIterations = 600'000; // owner_cfg_v2; changing this needs a new version.
constexpr char kPurpose[] = "StackChan K151 owner_cfg_v2 AES-256-GCM";
static_assert(kOwnerCodeAlphabet.size() == 32);

// ESP32-S3 SHA accelerator. Each PSA MAC allocates, locks and re-hashes the pads,
// which does not finish 600,000 iterations within the setup time limit.
struct ShaEngine {
  void begin() { esp_sha_acquire_hardware(); esp_sha_set_mode(SHA2_256); }
  void end() { esp_sha_release_hardware(); }
  void start(const Sha256Block& block, Sha256State& state) {
    esp_sha_block(SHA2_256, block.bytes.data(), true);
    esp_sha_read_digest_state(SHA2_256, state.bytes.data()); // Waits for the engine.
  }
  void resume(Sha256State& state, const Sha256Block& block) {
    esp_sha_write_digest_state(SHA2_256, state.bytes.data());
    esp_sha_block(SHA2_256, block.bytes.data(), false);
    esp_sha_read_digest_state(SHA2_256, state.bytes.data());
  }
};
}

bool K151OwnerCode::available() {
#if defined(CONFIG_FREERTOS_UNICORE) || defined(CONFIG_NVS_ENCRYPTION) || \
    defined(CONFIG_EFUSE_VIRTUAL) || !defined(CONFIG_ESP_COREDUMP_ENABLE_TO_NONE)
  return false;
#else
  return true;
#endif
}

bool K151OwnerCode::generate(std::span<char, kOwnerCodeLength> output) {
  if (stop_.load() || state() != State::idle || psa_crypto_init() != PSA_SUCCESS) return false;
  K151OwnerCodeNvs::Salt salt{};
  std::array<uint8_t, kOwnerCodeLength> random{};
  // Called only in the boot owner task's hardware-entropy setup window.
  const bool generated = psa_generate_random(salt.data(), salt.size()) == PSA_SUCCESS &&
      psa_generate_random(random.data(), random.size()) == PSA_SUCCESS && storage_.prepare_salt(salt);
  if (generated)
    for (size_t i = 0; i < output.size(); ++i) output[i] = kOwnerCodeAlphabet[random[i] & 31];
  wipe_secret(random.data(), random.size());
  return generated && !stop_.load();
}

bool K151OwnerCode::begin(OwnerCode code) {
  if (!available() || stop_.load() || state() != State::idle || !storage_.has_salt() ||
      !std::ranges::all_of(code, [](char c) {
        return kOwnerCodeAlphabet.find(c) != std::string_view::npos;
      })) return false;
  std::copy(code.begin(), code.end(), code_.begin());
  state_.store(State::deriving);
  // Keep display/cancel polling on core 0. No board or UI port belongs to the worker.
  // Time-slice with core 1's idle task so its watchdog still runs.
  if (xTaskCreatePinnedToCore(task, "owner_unlock", 6144, this, tskIDLE_PRIORITY, nullptr, 1) == pdPASS)
    return true;
  wipe_secret(reinterpret_cast<unsigned char*>(code_.data()), code_.size());
  state_.store(State::failed);
  return false;
}

void K151OwnerCode::task(void* self) {
  static_cast<K151OwnerCode*>(self)->derive();
  vTaskDelete(nullptr);
}

void K151OwnerCode::derive() {
  // Same PBKDF2-HMAC-SHA256 input as before: the purpose, then the stored salt.
  std::array<uint8_t, sizeof(kPurpose) - 1 + K151OwnerCodeNvs::Salt{}.size()> salt{};
  std::copy_n(kPurpose, sizeof(kPurpose) - 1, salt.begin());
  std::ranges::copy(storage_.salt(), salt.begin() + sizeof(kPurpose) - 1);
  std::array<uint8_t, 32> bytes{};
  ShaEngine sha;
  const auto running = [this] { return state() == State::deriving && !stop_.load(); };
  const bool computed = running() && psa_crypto_init() == PSA_SUCCESS && pbkdf2_sha256_self_test(sha) &&
      pbkdf2_hmac_sha256(sha, {reinterpret_cast<const uint8_t*>(code_.data()), code_.size()}, salt,
                         kIterations, running, std::span(bytes));
  wipe_secret(reinterpret_cast<unsigned char*>(code_.data()), code_.size());
  psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
  psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
  psa_set_key_bits(&attr, 256);
  psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
  psa_set_key_algorithm(&attr, PSA_ALG_GCM);
  psa_key_id_t derived = 0;
  const bool imported = computed &&
      psa_import_key(&attr, bytes.data(), bytes.size(), &derived) == PSA_SUCCESS;
  wipe_secret(bytes.data(), bytes.size());
  psa_reset_key_attributes(&attr);
  key_ = derived;
  auto expected = State::deriving;
  if (imported && !stop_.load() && state_.compare_exchange_strong(expected, State::ready)) return;
  if (derived) (void)psa_destroy_key(derived);
  state_.store(State::failed);
}

bool K151OwnerCode::clear_key() {
  if (state_.exchange(State::failed) != State::ready) return true;
  const auto key = std::exchange(key_, 0);
  return psa_destroy_key(key) == PSA_SUCCESS;
}

void K151OwnerCode::cancel() { (void)clear_key(); }

bool K151OwnerCode::seal(Plaintext plaintext, MutableRecord record) {
  if (stop_.load() || state() != State::ready) return false;
  bootloader_random_enable(); // Paid review is complete; WLAN and audio have not started.
  const bool sealed = K151OwnerCredentialCipher(key_).seal(plaintext, record);
  bootloader_random_disable();
  return clear_key() && sealed && !stop_.load();
}

bool K151OwnerCode::open(Record record, MutablePlaintext plaintext) {
  const bool opened = !stop_.load() && state() == State::ready &&
      K151OwnerCredentialCipher(key_).open(record, plaintext);
  if (clear_key() && opened && !stop_.load()) return true;
  wipe_secret(plaintext.data(), plaintext.size());
  return false;
}

} // namespace stackchan::standalone
