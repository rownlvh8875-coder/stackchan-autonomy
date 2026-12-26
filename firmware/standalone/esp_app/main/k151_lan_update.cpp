// SPDX-License-Identifier: MIT
#include "k151_lan_update.hpp"
#ifdef STACKCHAN_K151_LAN_UPDATE
#include <esp_app_desc.h>
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <psa/crypto.h>
#include <atomic>
#include <ctime>
#include <memory>

namespace stackchan::standalone::lan::update {
namespace {
using Part = const esp_partition_t*;
enum class Boot { unavailable, stable, testing, committing, expired };
std::atomic<Boot> phase{Boot::unavailable};
esp_timer_handle_t timer = nullptr;

int index_of(Part p) {
  if (!p || p->type != ESP_PARTITION_TYPE_APP || p->encrypted) return -1;
  const auto i = unsigned(p->subtype) - unsigned(ESP_PARTITION_SUBTYPE_APP_OTA_0);
  return slot_ok(i,p->address,p->size) ? int(i) : -1;
}
Part other(Part current) {
  const int i = index_of(current);
  if (i < 0 || esp_ota_get_app_partition_count() != 2) return nullptr;
  const auto sub = i ? ESP_PARTITION_SUBTYPE_APP_OTA_0 : ESP_PARTITION_SUBTYPE_APP_OTA_1;
  auto* p = esp_partition_find_first(ESP_PARTITION_TYPE_APP,sub,i ? "ota_0" : "ota_1");
  return index_of(p) == 1-i ? p : nullptr;
}
bool selected(Part p) {
  return p && esp_ota_get_boot_partition() == p;
}
bool valid(Part p) {
  esp_ota_img_states_t state{};
  return p && esp_ota_get_state_partition(p,&state) == ESP_OK && state == ESP_OTA_IMG_VALID;
}
std::string_view version() {
  const auto& v = esp_app_get_description()->version;
  return {v,strnlen(v,sizeof(v))};
}
bool digest_ok(Part target,const Request& req,uint8_t* block,const Allowed& allowed) {
  psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
  bool ok = psa_hash_setup(&hash,PSA_ALG_SHA_256) == PSA_SUCCESS;
  for (size_t offset=0; ok && offset < req.size; offset+=sector) {
    const auto n = std::min<size_t>(sector,req.size-offset);
    ok = allowed() && esp_partition_read(target,offset,block,n) == ESP_OK &&
         psa_hash_update(&hash,block,n) == PSA_SUCCESS;
    if (offset % (sector*32) == 0) vTaskDelay(1);
  }
  if (!ok) { (void)psa_hash_abort(&hash); return false; }
  return psa_hash_verify(&hash,req.sha.data(),req.sha.size()) == PSA_SUCCESS;
}
bool stage(Part target,const Request& req,const Pipe& io,const Allowed& allowed) {
  // Flash work runs only on the internal-stack owner, never on the PSRAM network worker.
  std::unique_ptr<uint8_t,decltype(&heap_caps_free)> data(
      static_cast<uint8_t*>(heap_caps_malloc(sector,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)),heap_caps_free);
  if (!data) return false;
  struct Writer {
    esp_ota_handle_t handle{};
    bool active = false;
    ~Writer() { if (active) (void)esp_ota_abort(handle); }
  } writer;
  for (uint32_t pos=0; pos < req.size;) {
    const auto n = std::min(sector,req.size-pos);
    if (!allowed() || io.read()!=n || !allowed()) return false;
    std::memcpy(data.get(),io.block,n);
    if (!pos) {
      if (!req.first_block({data.get(),n}) ||
          esp_ota_begin(target,OTA_WITH_SEQUENTIAL_WRITES,&writer.handle)!=ESP_OK) return false;
      writer.active = true;
    }
    if (esp_ota_write(writer.handle,data.get(),n)!=ESP_OK) return false;
    pos+=n;
    if (pos % (sector * window) == 0 && pos < req.size) {
      io.block[0]='A';
      if (!io.send(1)) return false;
      vTaskDelay(1);
    }
  }
  writer.active = false; // esp_ota_end consumes the handle, including on validation failure.
  if (esp_ota_end(writer.handle)!=ESP_OK || !digest_ok(target,req,data.get(),allowed)) return false;
  esp_app_desc_t desc{};
  return esp_ota_get_partition_description(target,&desc)==ESP_OK &&
         !std::memcmp(req.target.data(),desc.version,12) && !desc.version[12] &&
         !std::strncmp(desc.project_name,"k151_conversation_review",sizeof(desc.project_name));
}
} // namespace

void boot() {
  const auto current = esp_ota_get_running_partition();
  const auto fallback = other(current);
  if (!fallback || !selected(current)) return;
  if (valid(current)) { phase.store(Boot::stable); return; }
  // The factory bootloader is not replaced. A new app must explicitly reselect
  // itself after the paired laptop confirms a successful listening boot.
  esp_ota_img_states_t state{};
  esp_app_desc_t prev{};
  if (esp_ota_get_state_partition(current,&state)!=ESP_OK ||
      (state!=ESP_OTA_IMG_UNDEFINED && state!=ESP_OTA_IMG_PENDING_VERIFY && state!=ESP_OTA_IMG_NEW) ||
      !valid(fallback) || esp_ota_get_partition_description(fallback,&prev)!=ESP_OK ||
      std::strncmp(prev.project_name,"k151_conversation_review",sizeof(prev.project_name))) return;
  if (esp_ota_mark_app_invalid_rollback()!=ESP_OK || !selected(fallback)) return;
  phase.store(Boot::testing);
  esp_timer_create_args_t cfg{};
  cfg.name="ota_trial";
  cfg.callback=[](void*) {
    Boot expected=Boot::testing;
    if (phase.compare_exchange_strong(expected,Boot::expired)) esp_restart();
  };
  if (esp_timer_create(&cfg,&timer)!=ESP_OK || esp_timer_start_once(timer,180'000'000)!=ESP_OK)
    esp_restart();
}

bool authenticate(Request& req,std::span<const uint8_t> h,const uint8_t* challenge) {
  if (!req.parse(h,version(),std::time(nullptr))) return false;
  std::array<uint8_t,prefix_bytes+16> message{};
  std::copy_n(h.data(),prefix_bytes,message.data());
  std::copy_n(challenge,16,message.data()+prefix_bytes);
  psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
  constexpr auto alg = PSA_ALG_ECDSA(PSA_ALG_SHA_256);
  psa_set_key_usage_flags(&attr,PSA_KEY_USAGE_VERIFY_MESSAGE);
  psa_set_key_algorithm(&attr,alg);
  psa_set_key_type(&attr,PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
  psa_set_key_bits(&attr,256);
  psa_key_id_t key{};
  const bool loaded = psa_import_key(&attr,material+64,65,&key)==PSA_SUCCESS;
  psa_reset_key_attributes(&attr);
  if (!loaded) return false;
  const auto result=psa_verify_message(key,alg,message.data(),message.size(),
                                       h.data()+prefix_bytes,signature_bytes);
  (void)psa_destroy_key(key);
  return result==PSA_SUCCESS;
}

bool run(const Request& req,const Pipe& io,const Allowed& allowed) {
  const auto current=esp_ota_get_running_partition();
  const auto target=other(current);
  const auto state=phase.load();
  if (!target || !allowed() || !version_ok(version())) return false;
  const bool stable = state==Boot::stable && selected(current) && valid(current);
  const bool testing = state==Boot::testing && selected(target) && valid(target);
  if (!stable && !testing) return false;
  if (req.op=='S') {
    io.block[0]='R';
    io.block[1]=uint8_t(index_of(current));
    io.block[2]=uint8_t(testing);
    std::memcpy(io.block+3,version().data(),12);
    return io.send(15);
  }
  if (req.op=='C') {
    Boot expected=Boot::testing;
    if (!testing || !allowed() || !phase.compare_exchange_strong(expected,Boot::committing)) return false;
    if (esp_ota_set_boot_partition(current)!=ESP_OK || !selected(current) ||
        esp_ota_mark_app_valid_cancel_rollback()!=ESP_OK || !valid(current)) esp_restart();
    phase.store(Boot::stable);
    (void)esp_timer_stop(timer);
    io.block[0]='K';
    return io.send(1);
  }
  if (req.op!='I' || !stable) return false;
  io.block[0]='R';
  io.block[1]=uint8_t(index_of(target));
  if (!io.send(2) || !stage(target,req,io,allowed)) return false;
  io.block[0]='V';
  std::copy(req.sha.begin(),req.sha.end(),io.block+1);
  if (!io.send(33) || io.read()!=33 || io.block[0]!='B' ||
      std::memcmp(io.block+1,req.sha.data(),32) || !allowed() || !selected(current)) return false;
  if (esp_ota_set_boot_partition(target)!=ESP_OK) return false;
  io.block[0]='K';
  (void)io.send(1);
  vTaskDelay(pdMS_TO_TICKS(350));
  esp_restart();
}
} // namespace stackchan::standalone::lan::update
#endif
