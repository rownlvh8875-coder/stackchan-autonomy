// SPDX-License-Identifier: MIT
// Real runtime, audio hooks, wake/turn loop and API binding with host-only device doubles.
#include "k151_voice_runtime.hpp"
#include "k151_voice_bootstrap.hpp"
#include "k151_conversation_owner.hpp"
#include "k151_install_hold.hpp"
#include "k151_head_touch_owner.hpp"
#include "k151_display_stop.hpp"
#include "k151_lcd_panel.hpp"
#include "saved_owner_credentials_fixture.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <driver/gpio.h>
#include <esp_heap_caps.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <string_view>
#include <thread>
#include <utility>

#ifdef STACKCHAN_TEST_REALTIME_WIRE
#include <esp_crt_bundle.h>
#include <esp_transport_ws.h>
#endif

using namespace stackchan::standalone;

struct i2c_master_bus_t {};
struct i2c_master_dev_t {
  uint16_t address;
};
struct esp_timer {};
#ifdef STACKCHAN_TEST_REALTIME_WIRE
struct esp_transport {};
#endif

namespace {
std::string_view scenario;
std::atomic_bool owner{true}, consent{true}, stop{false};
std::atomic_bool budget_writes{true}, trusted_input{true};
std::array<uint8_t, 1> pack{0x12};
int64_t now_us = 1'000'000;
int network_starts = 0, network_polls = 0, network_stops = 0, codec_starts = 0, codec_stops = 0;
int model_starts = 0, model_stops = 0, mic_opens = 0, capture_reads = 0;
int calls = 0, plays = 0;
bool codec_running = false, mic_open = false, amp_open = false, model_loaded = false;
bool pending_pcm = false;
#ifdef STACKCHAN_TEST_REALTIME_WIRE
esp_transport tls_socket, ws_socket;
bool speech_connected = false, speech_requested = false;
std::string_view speech_event;
size_t speech_events_read = 0;
#endif
i2c_master_bus_t menu_bus;
bool board_bus_registered = true;
i2c_master_dev_t stop_expander{0x58}, stop_panel{0x38};
i2c_master_dev_handle_t stop_probe = nullptr;
unsigned stop_probe_closes = 0;
std::array<uint8_t, 2> stop_masks{}, initial_stop_masks{};
unsigned stop_mask_writes = 0;
bool restore_failed_once = false;
esp_timer stop_timer;
void (*stop_timer_callback)(void*) = nullptr;
std::atomic_int stop_gpio_level{1};
unsigned gpio_configures = 0, gpio_samples = 0, timer_creates = 0;
bool stop_timer_active = false;
unsigned panel_handoffs = 0;
unsigned wake_detections = 0;
std::vector<K151VoiceStatus> voice_status;
int board_task, other_task;
TaskHandle_t current_task = &board_task;
bool lvgl_on = false, setup_usb = false;
uint64_t review_started_ms = 0;
constexpr std::array kStopDuringRequest{
    "bootstrap_display_stop_during_stt", "bootstrap_display_stop_during_gpt",
    "bootstrap_display_stop_during_tts"};

const std::atomic_bool& stop_source() {
  return scenario.starts_with("bootstrap_") && scenario != "bootstrap_wrong_stop_binding"
       ? K151DisplayStop::flag() : stop;
}

bool conversation_case() { return scenario.starts_with("bootstrap_conversation_"); }
bool combined_before() { return scenario.starts_with("bootstrap_conversation_combined_before"); }
bool combined_after() { return scenario.starts_with("bootstrap_conversation_combined_after"); }
bool combined_trial() { return combined_before() || combined_after(); }
bool restored_conversation() {
  return scenario.starts_with("bootstrap_conversation_reboot_") || combined_after() ||
         scenario == "bootstrap_conversation_legacy_settings";
}
constexpr std::array<char, kOwnerCodeLength> test_code{
    '0','1','2','3','4','5','6','7','8','9','A','B','C','D','E','F'};
bool deriving_setup = false;
struct RuntimeTestUnlock final : OwnerUnlockPort {
  explicit RuntimeTestUnlock(SavedOwnerCredentials& saved) : saved(saved) {}
  ReadCode inspect() override { assert(!setup_usb && !calls); return ReadCode::found; }
  bool generate(std::span<char, kOwnerCodeLength>) override { return false; }
  bool begin(OwnerCode code) override {
    assert(std::ranges::equal(code, test_code) && !began && !setup_usb && !calls);
    began = now_us;
    return true;
  }
  State state() const override {
    return now_us - began < 100'000 ? State::deriving : State::ready;
  }
  SavedOwnerCredentials& credentials() override { return saved; }
  void cancel() override {}
  SavedOwnerCredentials& saved;
  int64_t began = 0;
};
bool initial_saved_conversation() {
  return scenario.starts_with("bootstrap_conversation_save_") || combined_before();
}
bool continuous_conversation() {
  return scenario == "bootstrap_conversation_continuous" ||
         scenario.starts_with("bootstrap_conversation_agent_") || restored_conversation() ||
         initial_saved_conversation();
}
// The agent runs only in the continuous owner loop, never in a bounded trial.
bool agent_conversation() { return continuous_conversation() && !combined_trial(); }
bool agent_memory() { return scenario == "bootstrap_conversation_agent_memory"; }
bool installed_conversation() { return scenario.starts_with("bootstrap_conversation_agent_installed"); }
unsigned alarm_chunks = 0;
bool agent_recovery() { return scenario.starts_with("bootstrap_conversation_agent_retry_"); }
int failed_turns = 0, failed_calls = 0;
bool realtime_conversation() {
  return conversation_case();
}
int failed_conversation_call() {
  if (scenario == "bootstrap_conversation_stt_failure" ||
      scenario == "bootstrap_conversation_combined_before_stt_failure") return 1;
  if (scenario == "bootstrap_conversation_agent_retry_stt") return 1;
  if (scenario == "bootstrap_conversation_agent_retry_gpt") return 2;
  if (scenario == "bootstrap_conversation_agent_retry_tts") return 3;
  if (scenario == "bootstrap_conversation_gpt_failure") return 2;
  if (scenario == "bootstrap_conversation_tts_failure") return 3;
  return 0;
}

void display_press() {
  assert(stop_timer_active && stop_timer_callback);
  stop_gpio_level = 0;
  // Simulate the independent ESP_TIMER_TASK while the caller is blocked.
  std::thread dispatch([] { stop_timer_callback(nullptr); });
  dispatch.join();
  stop_gpio_level = 1;
  assert(K151DisplayStop::flag());
}
int nvs_init_calls = 0, nvs_write_opens = 0, nvs_sets = 0, nvs_commits = 0;
std::vector<uint8_t> durable_budget, durable_profile{0x7b}, staged;
std::vector<uint8_t> durable_startup;
std::vector<uint8_t> durable_checkpoint;
std::vector<uint8_t> durable_notes;
std::vector<uint8_t> durable_volume;
bool head_on = false;
unsigned head_starts = 0;
size_t nvs_free_entries = 300;
bool staged_notes = false;
constexpr std::array<uint8_t, 32> kCombinedId{0x37};
std::vector<uint8_t> durable_owner_setup;
bool stop_owner_at_open = false, refuse_owner_commit = false;
bool code_nvs_case() { return scenario == "owner_code_nvs"; }
bool startup_nvs_case() { return scenario.starts_with("setup_startup_nvs"); }
bool head_nvs_case() { return scenario.starts_with("head_init_nvs"); }
std::vector<uint8_t> durable_head_init;
std::string_view owner_nvs_key() { return code_nvs_case() ? "owner_cfg_v2" : "owner_cfg_v1"; }
bool staged_profile = false;
bool staged_checkpoint = false;

std::optional<BudgetLedger> stored_budget(std::span<const uint8_t> bytes) {
  if (combined_trial()) {
    constexpr size_t header = 6 + kCombinedId.size();
    assert(bytes.size() > header + 4 && bytes[0] == 'B' && bytes[1] == 'T');
    bytes = bytes.subspan(header, bytes.size() - header - 4);
  }
  return BudgetLedger::restore(bytes);
}

struct Store final : AtomicKv {
  std::vector<uint8_t> budget;
  ReadValue read(std::string_view key, size_t max) override {
    assert(key == "budget" && budget.size() <= max);
    return budget.empty() ? ReadValue{ReadCode::missing, {}} :
                            ReadValue{ReadCode::found, budget};
  }
  bool commit(std::string_view key, std::span<const uint8_t> bytes) override {
    assert(key == "budget");
    budget.assign(bytes.begin(), bytes.end());
    return true;
  }
};

void seed_combined_checkpoint() {
  Store store;
  PersistentGuard prior(store, RebootTrialScope{kCombinedId, RebootTrialBoot::before_reboot});
  assert(prior.restore_budget_for_setup(true, [](const ReadValue& read) {
    return read.code == ReadCode::missing;
  }));
  assert(prior.admit_builtin_wake(1, true, true));
  assert(prior.reserve(static_cast<uint64_t>(std::time(nullptr)) - 120, true, true, 1));
  for (auto stage : {PaidStage::transcribe, PaidStage::respond, PaidStage::synthesize})
    assert(prior.authorize_step(stage, true, true));
  assert(prior.prepare_trial_reboot(true, [](std::span<const uint8_t> wire) {
    durable_checkpoint.assign(kCombinedId.begin(), kCombinedId.end());
    durable_checkpoint.insert(durable_checkpoint.end(), wire.begin(), wire.end());
    return true;
  }));
  if (scenario == "bootstrap_conversation_combined_after_spent") {
    PersistentGuard consumed(store, RebootTrialScope{kCombinedId, RebootTrialBoot::after_reboot});
    assert(consumed.restore_budget_for_setup(false, [](const ReadValue& read) {
      return std::ranges::equal(read.bytes, std::span(durable_checkpoint).subspan(kCombinedId.size()));
    }));
  }
  durable_budget = std::move(store.budget);
  if (scenario == "bootstrap_conversation_combined_after_bad_checkpoint")
    durable_checkpoint.back() ^= 1;
  if (scenario == "bootstrap_conversation_combined_after_missing_checkpoint")
    durable_checkpoint.clear();
}

bool control_open(const audio_codec_ctrl_if_t*) { return true; }
int register_op(const audio_codec_ctrl_if_t*, int, int, void*, int) { return 0; }
int control_info(const audio_codec_ctrl_if_t*, audio_codec_ctrl_info_t*) { return 0; }

audio_codec_ctrl_if_t fake_control() {
  audio_codec_ctrl_if_t ctrl{};
  ctrl.is_open = control_open;
  ctrl.read_reg = register_op;
  ctrl.write_reg = register_op;
  ctrl.get_info = control_info;
  return ctrl;
}
const audio_codec_ctrl_if_t control = fake_control();
}

extern "C" int64_t esp_timer_get_time() { return now_us; }
TaskHandle_t xTaskGetCurrentTaskHandle() { return current_task; }
int xPortGetCoreID() { return 0; }
extern "C" bool lv_is_initialized() { return lvgl_on; }
extern "C" void lv_init() { assert(board_bus_registered); lvgl_on = true; }
extern "C" void lv_deinit() { assert(!setup_usb && !codec_running); lvgl_on = false; }
namespace stackchan::standalone {
bool restore_board_setup(i2c_master_bus_handle_t bus) { return bus == &menu_bus; }
}
extern "C" esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t* config,
                                       i2c_master_bus_handle_t* out) {
  assert(conversation_case() && !board_bus_registered && config->i2c_port == I2C_NUM_1);
  board_bus_registered = true;
  *out = &menu_bus;
  return ESP_OK;
}
extern "C" esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t bus) {
  assert(bus == &menu_bus && board_bus_registered && !stop_probe && !stop_timer_active);
  assert(!lvgl_on && !setup_usb && !codec_running && !model_loaded);
  board_bus_registered = false;
  return ESP_OK;
}

extern "C" esp_err_t i2c_master_bus_add_device(
    i2c_master_bus_handle_t bus, const i2c_device_config_t* config,
    i2c_master_dev_handle_t* device) {
  assert(bus == &menu_bus && board_bus_registered && !stop_timer_active && !stop_probe);
  assert(panel_handoffs == 1);
  assert(config->dev_addr_length == I2C_ADDR_BIT_LEN_7 && config->scl_speed_hz == 100'000);
  assert(config->device_address == stop_expander.address ||
         config->device_address == stop_panel.address);
  *device = stop_probe = config->device_address == stop_expander.address
                      ? &stop_expander : &stop_panel;
  return ESP_OK;
}
extern "C" esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t device) {
  assert(device == stop_probe && !stop_timer_active);
  if (++stop_probe_closes == 1 && scenario == "bootstrap_stop_probe_busy")
    return ESP_ERR_INVALID_STATE;
  stop_probe = nullptr;
  return ESP_OK;
}
extern "C" esp_err_t i2c_master_transmit_receive(
    i2c_master_dev_handle_t device, const uint8_t* reg, size_t size,
    uint8_t* value, size_t count, int timeout_ms) {
  assert(device == stop_probe && !stop_timer_active);
  assert(size == 1 && count == 1 && timeout_ms == 30);
  if (nvs_init_calls) assert(device == &stop_expander && (*reg == 0x06 || *reg == 0x07));
  if (device == &stop_panel) {
    assert(*reg == 0xa4);
    *value = scenario == "bootstrap_stop_panel_polling" ? 0 : 1;
    return ESP_OK;
  }
  assert(device == &stop_expander);
  switch (*reg) {
    case 0x10: *value = scenario == "bootstrap_stop_irq_bad_id" ? 0 : 0x23; break;
    case 0x12:
    case 0x13: *value = 0xff; break;
    case 0x04: *value = 0x18; break;
    case 0x05: *value = scenario == "bootstrap_stop_irq_bad_direction" ? 0x08 : 0x0c; break;
    case 0x06:
    case 0x07: *value = stop_masks[*reg - 0x06]; break;
    default: assert(false); // No read of either interrupt-clearing register.
  }
  return ESP_OK;
}
extern "C" esp_err_t i2c_master_transmit(i2c_master_dev_handle_t device,
                                          const uint8_t* command, size_t len, int timeout_ms) {
  assert(device == &stop_expander && device == stop_probe && !stop_timer_active);
  assert(len == 2 && timeout_ms == 30 && (command[0] == 0x06 || command[0] == 0x07));
  ++stop_mask_writes;
  const auto port = command[0] - 0x06;
  if (scenario == "bootstrap_stop_mask_readback_failed" && stop_mask_writes == 2)
    return ESP_OK;
  stop_masks[port] = command[1];
  if (scenario == "bootstrap_stop_mask_write_failed" && stop_mask_writes == 1)
    return ESP_FAIL; // Error after the simulated device accepted the write.
  if ((scenario == "bootstrap_display_stop_restore_retry" ||
       scenario == "bootstrap_stop_arming_restore_retry") && port == 0 &&
      command[1] == initial_stop_masks[port] && !restore_failed_once) {
    restore_failed_once = true;
    return ESP_FAIL;
  }
  return ESP_OK;
}
extern "C" esp_err_t gpio_config(const gpio_config_t* gpio) {
  assert(!nvs_init_calls && (!stop_probe || stop_probe == &stop_expander) && !stop_timer_active);
  assert(gpio->pin_bit_mask == (1UL << GPIO_NUM_21) && gpio->mode == GPIO_MODE_INPUT &&
         gpio->pull_up_en == GPIO_PULLUP_DISABLE && gpio->pull_down_en == GPIO_PULLDOWN_DISABLE &&
         gpio->intr_type == GPIO_INTR_DISABLE);
  ++gpio_configures;
  if (scenario == "bootstrap_stop_held_at_arm") stop_gpio_level = 0;
  return scenario == "bootstrap_stop_gpio_error" ||
         scenario == "bootstrap_stop_arming_restore_retry" ? ESP_FAIL : ESP_OK;
}
extern "C" int gpio_get_level(gpio_num_t gpio) {
  assert(gpio == GPIO_NUM_21 && gpio_configures == 1);
  assert(!stop_probe || stop_probe == &stop_expander);
  ++gpio_samples;
  return stop_gpio_level.load();
}
extern "C" esp_err_t esp_timer_create(const esp_timer_create_args_t* args,
                                       esp_timer_handle_t* handle) {
  assert(args->callback && !args->arg && args->dispatch_method == ESP_TIMER_TASK &&
         args->skip_unhandled_events && !stop_timer_callback && gpio_samples == 1);
  ++timer_creates;
  if (scenario == "bootstrap_stop_timer_create") return ESP_ERR_NO_MEM;
  stop_timer_callback = args->callback;
  *handle = &stop_timer;
  return ESP_OK;
}
extern "C" esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t period_us) {
  assert(timer == &stop_timer && stop_timer_callback && !stop_timer_active && period_us == 10'000);
  if (scenario == "bootstrap_stop_timer_start") return ESP_FAIL;
  stop_timer_active = true;
  if (scenario == "bootstrap_stop_before_budget") stop_gpio_level = 0;
  if (scenario == "bootstrap_stop_consent_lost_arming") consent = false;
  return ESP_OK;
}
extern "C" esp_err_t esp_timer_stop(esp_timer_handle_t timer) {
  assert(timer == &stop_timer && K151DisplayStop::flag());
  return std::exchange(stop_timer_active, false) ? ESP_OK : ESP_ERR_INVALID_STATE;
}
extern "C" esp_err_t esp_timer_delete(esp_timer_handle_t timer) {
  assert(timer == &stop_timer && stop_timer_callback && !stop_timer_active);
  const auto late_callback = std::exchange(stop_timer_callback, nullptr);
  const auto reads_before = gpio_samples;
  late_callback(nullptr);
  assert(gpio_samples == reads_before); // An already dispatched callback is harmless.
  return ESP_OK;
}
extern "C" void heap_caps_get_info(multi_heap_info_t* info, uint32_t caps) {
  const bool available = scenario != "low_heap_after_model" || !model_loaded;
  const size_t size = !available ? 0 : (caps & MALLOC_CAP_SPIRAM) ? 5'000'000 : 256'000;
  *info = {size, size};
}
extern "C" void* heap_caps_malloc(size_t size, uint32_t caps) {
  assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  return std::malloc(size);
}
extern "C" void heap_caps_free(void* pcm) { std::free(pcm); }
extern "C" bool esp_ptr_external_ram(const void*) { return true; }

extern "C" esp_err_t nvs_flash_init() {
  if (scenario != "bootstrap_scopes_separate" && scenario != "owner_nvs" && !code_nvs_case() &&
      !startup_nvs_case() && !head_nvs_case()) {
    assert(stop_timer_active && (stop_masks[0] & 0x18) == 0x18 && (stop_masks[1] & 0x0c) == 0x08);
  }
  ++nvs_init_calls;
  if (scenario == "bootstrap_bus_lost_at_init") board_bus_registered = false;
  return scenario == "bootstrap_nvs_init_error" ? ESP_FAIL : ESP_OK;
}
extern "C" esp_err_t nvs_open(const char* space, nvs_open_mode_t mode, nvs_handle_t* handle) {
  if (std::string_view{space} == "sc_owner") {
    assert(scenario == "owner_nvs" || code_nvs_case());
    if (mode == NVS_READONLY && durable_owner_setup.empty()) return ESP_ERR_NVS_NOT_FOUND;
    *handle = mode == NVS_READONLY ? 3 : 4;
    if (mode == NVS_READWRITE && stop_owner_at_open) stop = true;
    return ESP_OK;
  }
  if (std::string_view{space} == "sc_diag") {
    assert(head_nvs_case());
    *handle = mode == NVS_READONLY ? 5 : 6;
    return ESP_OK;
  }
  assert(std::string_view{space} == "sc_gpt");
  if (scenario == "bootstrap_nvs_read_error") return ESP_FAIL;
  *handle = mode == NVS_READONLY ? 1 : 2;
  if (mode == NVS_READWRITE) {
    ++nvs_write_opens;
    if (scenario == "bootstrap_revoked_at_open") budget_writes = false;
  }
  return ESP_OK;
}
extern "C" esp_err_t nvs_get_blob(nvs_handle_t handle, const char* key, void* out, size_t* len) {
  if (handle == 3) {
    assert(std::string_view{key} == owner_nvs_key());
    if (out) {
      assert(*len == durable_owner_setup.size());
      std::memcpy(out, durable_owner_setup.data(), *len);
    }
    *len = durable_owner_setup.size();
    return ESP_OK;
  }
  if (handle == 5) {
    assert(head_nvs_case() && std::string_view{key} == "head_init");
    if (durable_head_init.empty()) return ESP_ERR_NVS_NOT_FOUND;
    if (out) {
      assert(*len == durable_head_init.size());
      std::memcpy(out, durable_head_init.data(), *len);
      if (scenario == "head_init_nvs_readback_mismatch") static_cast<uint8_t*>(out)[45] ^= 1;
    }
    *len = durable_head_init.size();
    return ESP_OK;
  }
  if (std::string_view{key} == IsolatedNvs::kAgentNotesKey) {
    assert(handle == 1 && (conversation_case() ? agent_conversation() : scenario.starts_with("bootstrap_")));
    if (durable_notes.empty()) return ESP_ERR_NVS_NOT_FOUND;
    if (out) std::memcpy(out, durable_notes.data(), durable_notes.size());
    *len = durable_notes.size();
    return ESP_OK;
  }
  if (std::string_view{key} == IsolatedNvs::kAgentVolumeKey) {
    assert(handle == 1 && (conversation_case() ? agent_conversation() : scenario.starts_with("bootstrap_")));
    if (durable_volume.empty()) return ESP_ERR_NVS_NOT_FOUND;
    if (out) std::memcpy(out, durable_volume.data(), durable_volume.size());
    *len = durable_volume.size();
    return ESP_OK;
  }
  if (std::string_view{key} == IsolatedNvs::kAgentHabitsKey) return ESP_ERR_NVS_NOT_FOUND;
  const bool checkpoint = std::string_view{key} == IsolatedNvs::kTrialCheckpointKey;
  const auto plain_key = startup_nvs_case() ? "setup_startup" : "budget";
  assert(handle == 1 && (checkpoint ? combined_trial() : std::string_view{key} == plain_key));
  const auto& data = startup_nvs_case() ? durable_startup : checkpoint ? durable_checkpoint : durable_budget;
  if (data.empty()) return ESP_ERR_NVS_NOT_FOUND;
  if (out) {
    assert(*len == data.size());
    std::memcpy(out, data.data(), *len);
    if (scenario == "bootstrap_readback_error") static_cast<uint8_t*>(out)[0] ^= 1;
    if (scenario == "bootstrap_bus_lost_during_restore") board_bus_registered = false;
  }
  *len = data.size();
  return ESP_OK;
}
extern "C" esp_err_t nvs_set_blob(nvs_handle_t handle, const char* key, const void* bytes,
                                  size_t size) {
  if (handle == 4) {
    assert(std::string_view{key} == owner_nvs_key() &&
           size == (code_nvs_case() ? 371U : 351U) && !stop.load());
    const auto* data = static_cast<const uint8_t*>(bytes);
    staged.assign(data, data + size);
    ++nvs_sets;
    return ESP_OK;
  }
  if (handle == 6) {
    assert(head_nvs_case() && std::string_view{key} == "head_init" && size == 53 && !stop.load());
    const auto* data = static_cast<const uint8_t*>(bytes);
    staged.assign(data, data + size);
    ++nvs_sets;
    return ESP_OK;
  }
  assert(handle == 2);
  if (startup_nvs_case()) {
    assert(std::string_view{key} == "setup_startup" && size == 43 && !stop.load());
    const auto* data = static_cast<const uint8_t*>(bytes);
    staged.assign(data, data + size);
    ++nvs_sets;
    return ESP_OK;
  }
  staged_profile = std::string_view{key} == "wake_profile";
  staged_checkpoint = std::string_view{key} == IsolatedNvs::kTrialCheckpointKey;
  staged_notes = std::string_view{key} == IsolatedNvs::kAgentNotesKey;
  if (staged_notes) assert(agent_memory() && budget_writes && consent && !stop_source());
  else assert(staged_profile ? scenario == "bootstrap_scopes_separate" :
                        ((std::string_view{key} == "budget" || (staged_checkpoint && combined_before())) &&
                         budget_writes && consent && !stop_source()));
  assert(!mic_open && !amp_open);
  ++nvs_sets;
  const auto* data = static_cast<const uint8_t*>(bytes);
  staged.assign(data, data + size);
  return ESP_OK;
}
extern "C" esp_err_t nvs_commit(nvs_handle_t handle) {
  if (handle == 4) {
    if (refuse_owner_commit) return ESP_FAIL;
    durable_owner_setup = staged;
    ++nvs_commits;
    return ESP_OK;
  }
  if (handle == 6) {
    assert(head_nvs_case());
    ++nvs_commits;
    if (scenario == "head_init_nvs_commit_failed") return ESP_FAIL;
    durable_head_init = staged;
    return ESP_OK;
  }
  assert(handle == 2);
  ++nvs_commits;
  if (startup_nvs_case()) {
    if (scenario == "setup_startup_nvs_failed") return ESP_FAIL;
    durable_startup = staged;
    return ESP_OK;
  }
  if (scenario == "bootstrap_commit_error") return ESP_FAIL;
  (staged_notes ? durable_notes : staged_profile ? durable_profile : staged_checkpoint ? durable_checkpoint : durable_budget) = staged;
  if (scenario == "bootstrap_stop_at_reservation" && nvs_commits == 2) display_press();
  return ESP_OK;
}
extern "C" esp_err_t nvs_get_stats(const char* partition, nvs_stats_t* stats) {
  assert(!partition && stats && agent_memory());
  *stats = {};
  stats->available_entries = nvs_free_entries;
  return ESP_OK;
}
extern "C" void nvs_close(nvs_handle_t handle) {
  assert(handle >= 1 && handle <= (head_nvs_case() ? 6U : 4U));
}

extern "C" esp_err_t i2c_master_get_bus_handle(i2c_port_t port, i2c_master_bus_handle_t* out) {
  assert(port == I2C_NUM_1);
  if (!board_bus_registered) return ESP_ERR_INVALID_STATE;
  *out = &menu_bus;
  return ESP_OK;
}

namespace stackchan::standalone {
bool K151InstallHold::device_activation_allowed() { return scenario != "bootstrap_hold"; }
K151LcdPanel::~K151LcdPanel() = default;
bool K151LcdPanel::start(i2c_master_bus_handle_t bus, bool owner_task) {
  return bus == &menu_bus && owner_task && lvgl_on;
}
bool K151LcdPanel::shutdown() { return !setup_usb && !stop_probe && !stop_timer_active; }
bool K151LcdPanel::handoff_stop_input(i2c_master_bus_handle_t bus,
                                      const std::atomic_bool& expected_stop) {
  assert(bus == &menu_bus && &expected_stop == &stop_ && &expected_stop == &stop_source());
  assert(!stop_ && !stop_probe && !stop_timer_active && !network_starts && !nvs_init_calls);
  assert(++panel_handoffs == 1);
  return scenario != "bootstrap_stop_lcd_handoff_refused";
}
K151HeadTouchOwner::~K151HeadTouchOwner() = default;
bool K151HeadTouchOwner::attach_for_setup(i2c_master_bus_handle_t bus, bool exact, bool exclusive) {
  return bus == &menu_bus && exact && exclusive;
}
TouchConsentEvent K151HeadTouchOwner::poll_once(uint64_t) {
  if (setup_usb) return TouchConsentEvent::final_confirmed;
  owner_mode_ = true;
  return TouchConsentEvent::owner_window_open;
}
bool K151HeadTouchOwner::detach() { owner_mode_ = false; return !setup_usb; }
bool K151FaceTask::stop() { return true; } // Drawing has its own harness.
// The motors have their own harness too. Here only when they may run counts.
bool K151HeadMotion::start(i2c_master_bus_handle_t given) {
  assert(K151CodecPort::is_registered_board_bus(given) && !head_on && !mic_open && !amp_open && !stop_source());
  ++head_starts;
  head_on = !scenario.ends_with("retry_gpt"); // A robot without working motors still talks.
  return head_on;
}
bool K151HeadMotion::stop() { head_on = false; return true; }
bool K151HeadMotion::send(std::span<const uint8_t>) { return false; }
std::size_t K151HeadMotion::request(std::span<const uint8_t>, std::span<uint8_t>) { return 0; }
bool K151SetupLvgl::attach(K151LcdPanel&, bool exact, bool lock, bool local) {
  return exact && lock && local && lvgl_on;
}
bool K151SetupLvgl::present(TouchConsentPhase, OwnerSetupPhase, bool, bool, bool lock) {
  return lock && lvgl_on;
}
bool K151SetupLvgl::begin_head_setup(bool save_after_pairing) {
  return save_after_pairing == (restored_conversation() || initial_saved_conversation()) &&
         lvgl_on && !setup_usb && !network_starts;
}
bool K151SetupLvgl::present_head_setup_phase(TouchConsentPhase) { return false; }
bool K151SetupLvgl::present_saved_setup() {
  return restored_conversation() && lvgl_on && !setup_usb && !network_starts;
}
bool K151SetupLvgl::present_unlock(UnlockScreen screen, const OwnerCode* generated) {
  assert(restored_conversation() && !generated && !setup_usb && !network_starts);
  assert(screen == UnlockScreen::enter || screen == UnlockScreen::deriving);
  deriving_setup = screen == UnlockScreen::deriving;
  if (!deriving_setup) unlock_input_.set_generated(test_code);
  return true;
}
K151SetupLvgl::UnlockChoice K151SetupLvgl::poll_unlock() {
  assert(restored_conversation() && !setup_usb && !network_starts);
  return deriving_setup ? UnlockChoice::waiting : UnlockChoice::confirm;
}
bool K151SetupLvgl::present_unlock_failure(UnlockFailure) { return false; }
bool K151SetupLvgl::present_installed_setup() {
  assert(installed_conversation() && lvgl_on && !setup_usb && !network_starts);
  return true;
}
bool K151SetupLvgl::finish_unlock(bool restored) {
  return restored && deriving_setup && lvgl_on && !setup_usb && !network_starts;
}
bool K151SetupLvgl::detach(bool lock) { return lock && !setup_usb && !codec_running; }
bool K151SetupLvgl::begin_voice_review(uint64_t now, bool first, bool lock, bool one_turn,
                                       std::optional<RebootTrialBoot> trial) {
  assert(!installed_conversation() && first == !restored_conversation());
  assert(lock && !setup_usb && !network_starts && !nvs_init_calls);
  assert(one_turn == !continuous_conversation());
  const auto expected = combined_trial() ? std::optional{combined_before()
        ? RebootTrialBoot::before_reboot : RebootTrialBoot::after_reboot} : std::nullopt;
  assert(trial == expected);
  review_started_ms = now;
  return true;
}
K151SetupLvgl::ReviewResult K151SetupLvgl::poll_voice_review(uint64_t now, bool lock) {
  assert(lock && review_started_ms && !setup_usb && !network_starts && !nvs_init_calls);
  return now - review_started_ms >= 1200 ? ReviewResult::approved : ReviewResult::waiting;
}
// The unlock-code path is covered by the owner-session harness.
bool K151SetupLvgl::approve_unlocked_voice() { return installed_conversation(); }
bool K151SetupLvgl::present_voice_status(K151VoiceStatus status, uint32_t wait_seconds,
                                         RobotFace face) {
  if (status == K151VoiceStatus::playing && agent_conversation()) assert(face == RobotFace::happy);
  if (status == K151VoiceStatus::budget_wait)
    assert(wait_seconds > 0 && wait_seconds <= 60 && !mic_open && !amp_open);
  assert(conversation_case() && lvgl_on && stop_timer_active && !setup_usb && !K151DisplayStop::flag());
  if (!voice_status.empty() && voice_status.back() == status) return true;
  voice_status.push_back(status);
  const int calls_this_turn = calls - 3 * plays - failed_calls;
  if (status == K151VoiceStatus::connecting)
    assert(nvs_init_calls == int(combined_trial()) && !network_starts);
  if (status == K151VoiceStatus::checking_budget)
    assert(combined_trial() && !nvs_init_calls && !network_starts);
  if (status == K151VoiceStatus::budget_verified)
    assert(combined_after() && !network_starts && nvs_commits == 1);
  if (status == K151VoiceStatus::question || status == K151VoiceStatus::recording)
    assert(mic_open && calls_this_turn == 0);
  switch (status) {
    case K151VoiceStatus::transcribing: assert(!mic_open && !amp_open && calls_this_turn == 0); break;
    case K151VoiceStatus::generating: assert(!mic_open && !amp_open && calls_this_turn == 1); break;
    case K151VoiceStatus::synthesizing: assert(!mic_open && !amp_open && calls_this_turn == 2); break;
    case K151VoiceStatus::playing: assert(!mic_open && !amp_open && calls_this_turn == 3); break;
    default: break;
  }
  if (status == K151VoiceStatus::trial_finished || status == K151VoiceStatus::reboot_ready) {
    const int completed_turns = combined_after() ? 2 : 1;
    assert(mic_opens == 2 * completed_turns + 1 && plays == completed_turns &&
           !mic_open && !amp_open && !pending_pcm);
    assert(!codec_running && !model_loaded && codec_stops == 1 && network_stops == 1);
  }
  if (status == K151VoiceStatus::reboot_ready &&
      scenario == "bootstrap_conversation_combined_before_stop_at_frame") display_press();
  if (status == K151VoiceStatus::transcribing && scenario == "bootstrap_conversation_stop_during_display")
    display_press();
  return !K151DisplayStop::flag();
}
static std::optional<K151OwnerStorageStatus> owner_storage_status;
bool K151SetupLvgl::present_owner_storage_status(K151OwnerStorageStatus status) {
  assert(conversation_case() && lvgl_on && stop_timer_active && !setup_usb && !network_starts);
  assert(!mic_open && !amp_open && !calls && !owner_storage_status);
  owner_storage_status = status;
  return !K151DisplayStop::flag();
}
bool K151SetupLvgl::present_voice_failure(const char* restart_code) {
  assert((restart_code != nullptr) == installed_conversation());
  assert(conversation_case() && lvgl_on && stop_timer_active && !setup_usb);
  assert(!mic_open && !amp_open && !model_loaded && !codec_running);
  return !voice_status.empty() && !K151DisplayStop::flag();
}
bool K151SetupLvgl::present_model_check() {
  assert(lvgl_on && !setup_usb && !mic_open && !amp_open && !codec_running && !model_loaded);
  assert((!calls && !network_starts) || (network_stops == 1 && stop_timer_active));
  return !K151DisplayStop::flag();
}
void K151SecurePcSetup::stop() {}
K151ScpsUsbPort::~K151ScpsUsbPort() { assert(!setup_usb); }
std::optional<scpswire::SetupFailure> K151ScpsUsbPort::start(
    uint64_t, bool exact, bool panel, bool uart, bool exclusive) {
  assert(exact && panel && uart && exclusive && lvgl_on && !restored_conversation());
  running_ = setup_usb = true;
  return std::nullopt;
}
bool K151ScpsUsbPort::poll_once(uint64_t, bool lock) { return lock && setup_usb; }
bool K151ScpsUsbPort::finalize_after_touch(uint64_t now) {
  constexpr std::array<uint8_t, 4> ssid{'t', 'e', 's', 't'};
  return setup_.arm(now) && setup_.submit_wifi(ssid, "mock-password", now) &&
         setup_.submit_api_key("not-a-real-key-test", now,
             scenario == "bootstrap_conversation_missing_model" ? SpeechModel::none
                                                                : SpeechModel::realtime_mini) &&
         setup_.confirm(now, true);
}
bool K151ScpsUsbPort::close_completed_transport() { return shutdown(); }
bool K151ScpsUsbPort::shutdown() { running_ = setup_usb = false; return true; }
bool K151HeadTouchOwner::finish_owner_setup(K151LocalOwnerSetup& setup, uint64_t now_ms) {
  return setup.confirm(now_ms, true); // This host fixture supplies the physical confirmation.
}

K151BoundedI2s::K151BoundedI2s() : audio_codec_data_if_t{} {}
K151CodecPort::~K151CodecPort() { assert(!codec_running); }
bool K151CodecPort::playback_enabled_by_build() { return scenario != "hold_build"; }
bool K151CodecPort::is_registered_board_bus(i2c_master_bus_handle_t bus) {
  return bus == &menu_bus && board_bus_registered;
}
bool K151CodecPort::prepare(const std::atomic_bool& given_owner,
                           const std::atomic_bool& given_stop,
                           const K151AudioBoardEvidence& evidence,
                           i2c_master_bus_handle_t borrowed_bus) {
  assert(borrowed_bus == &menu_bus);
  if (!is_registered_board_bus(borrowed_bus)) return false;
  assert((conversation_case() || &given_owner == &owner) &&
         &given_stop == &stop_source() && given_owner && !given_stop && consent);
  assert(evidence.verified() && network_polls == 2 && !codec_running);
  ++codec_starts;
  if (scenario == "codec_failure") return false;
  assert(in_control_.attach(&control) && out_control_.attach(&control));
  owner_ = &given_owner;
  stop_ = &given_stop;
  prepared_ = codec_running = true;
  if (scenario == "revoke_during_codec") consent = false;
  return true;
}
bool K151CodecPort::playback_available() const { return prepared(); }
bool K151CodecPort::capture_idle() const { return codec_running && !mic_open && !amp_open; }
bool K151CodecPort::start_fresh_capture() {
  assert(capture_idle() && model_loaded && consent && !stop_source());
  ++mic_opens;
  capture_reads = 0;
  wake_detections = 0;
  return mic_open = true;
}
bool K151CodecPort::microphone_off() { mic_open = false; return true; }
bool K151CodecPort::capture_mono_24k(std::span<int16_t> pcm) {
  assert(mic_open && !amp_open && pcm.size() == 240);
  const int frame = capture_reads++ / 2;
  const int onset = QuestionCapture::kInitialQuietFrames;
  const bool question_capture = mic_opens == 2 ||
      (continuous_conversation() && mic_opens == (installed_conversation() ? 3 : 4));
  const bool question_frame = question_capture && frame >= onset && frame < onset + int(QuestionCapture::kMinVoicedFrames) &&
      scenario != "bootstrap_conversation_combined_before_no_question";
  const int16_t level = mic_opens == 2 ? 2000 : 2400;
  std::fill(pcm.begin(), pcm.end(), question_frame ? level : 0);
  return true;
}
bool K151CodecPort::speaker_on(const std::atomic_bool& given_consent) {
  assert((conversation_case() || &given_consent == &consent) &&
         given_consent && !stop_source() && capture_idle() &&
         (calls == 3 * (plays + 1) + failed_calls || (installed_conversation() && plays == 2)));
  // The owner's saved loudness, or the quiet setting of the hardware trials.
  const auto level = durable_volume.empty() ? speaker::kDefaultLevel : durable_volume[0];
  if (agent_conversation()) assert(volume() == speaker::driver_volume(level));
  else if (conversation_case()) assert(volume() == speaker::kBenchVolume);
#ifdef STACKCHAN_TEST_REALTIME_WIRE
  assert(!speech_connected && speech_requested);
#endif
  return amp_open = true;
}
bool K151CodecPort::play_mono_24k(std::span<const int16_t> pcm) {
  assert(amp_open && !mic_open);
  if (installed_conversation() && plays == 2) { // Local timer sound, no request.
    assert(calls == 6 && voice_status.back() == K151VoiceStatus::alarm);
    ++alarm_chunks;
    return pending_pcm = true;
  }
#ifdef STACKCHAN_TEST_REALTIME_WIRE
  assert(pcm.size() == 1 && pcm.front() == (plays == 0 ? 10 : 20));
#else
  assert(pcm.size() == 240 && pcm.front() == 10);
#endif
  if (scenario == "bootstrap_conversation_combined_before_playback_failure") return false;
  ++plays;
  if (plays == 2 && (scenario == "bootstrap_conversation_reboot_stop_playback" ||
                    scenario == "bootstrap_conversation_combined_after"))
    display_press();
  return pending_pcm = true;
}
bool K151CodecPort::wait_for_tx_tail(const std::atomic_bool&, const std::atomic_bool&,
                                    const std::atomic_bool&) {
  return pending_pcm && amp_open;
}
bool K151CodecPort::drain_output_before_mute() {
  return std::exchange(pending_pcm, false) && amp_open;
}
bool k151_hear_talk_over(TalkOver&, std::span<const int16_t, 240>, std::span<const int16_t, 240>) { std::abort(); }
bool K151CodecPort::listen_while_speaking(HearTalkOver) { std::abort(); } // Only with the live service.
void K151CodecPort::expect_voice(float) { std::abort(); }
void K151CodecPort::interruption_meant(bool) { std::abort(); }
bool K151CodecPort::speaker_off(const std::atomic_bool*) { amp_open = false; return true; }
bool K151CodecPort::shutdown() {
  assert(!mic_open && !amp_open);
  if (codec_running) {
    ++codec_stops;
    if (scenario == "bootstrap_conversation_stop_during_release" ||
        scenario == "bootstrap_conversation_combined_before_stop_at_release") display_press();
  }
  prepared_ = codec_running = false;
  if (scenario == "bootstrap_conversation_unverified_release") cleanup_unverified_ = true;
  return true;
}

K151WifiTimePort::~K151WifiTimePort() = default;
bool K151WifiTimePort::start(bool, bool, std::span<const uint8_t>, std::string_view,
                            std::string_view, const std::atomic_bool&) {
  ++network_starts;
  if (scenario.starts_with("bootstrap_")) {
    assert(stored_budget(durable_budget).has_value());
    if (scenario == "bootstrap_wifi_revoke_owner") owner = false;
    if (scenario == "bootstrap_wifi_revoke_storage") budget_writes = false;
  }
  return active_ = true;
}
bool K151WifiTimePort::poll(const std::atomic_bool&) {
  assert(active());
  ++network_polls;
  admission_ready_ = network_polls >= 2;
  if (scenario == "revoke_during_poll") consent = false;
  return scenario != "network_failure" &&
      !(scenario == "bootstrap_conversation_combined_before_wifi_failure" && network_polls >= 2);
}
bool K151WifiTimePort::shutdown() {
  assert(!codec_running && !model_loaded);
  if (active_.exchange(false)) ++network_stops;
  admission_ready_ = false;
  return true;
}
bool K151WifiTimePort::live_network_ready() const { return active() && admission_ready_.load(); }
bool K151WifiTimePort::copy_api_key(EphemeralApiKey& out) const {
  return live_network_ready() && out.load("mock-only-credential");
}

bool K151WakeTask::stop() { return true; } // The recognizer above it is a double here.
bool K151PhraseWakePort::prepare_embedded(const std::atomic_bool& given_owner,
                                      const std::atomic_bool& given_stop,
                                      std::span<const uint8_t> supplied) {
  assert((conversation_case() || &given_owner == &owner) && given_owner &&
         &given_stop == &stop_source() && supplied.data() == pack.data());
  assert(codec_running && !mic_open && !amp_open && consent && !given_stop);
  ++model_starts;
  if (scenario == "model_failure") return false;
  format_ = {16000, 160, 1, 16};
  if (scenario == "stop_during_model") stop = true;
  return model_loaded = true;
}
bool K151PhraseWakePort::ready() const { return model_loaded && owner && !stop_source(); }
bool K151PhraseWakePort::reset() { return ready(); }
NativeWakeResult K151PhraseWakePort::detect(std::span<int16_t>) {
  if (conversation_case() && wake_detections++ < 2) return NativeWakeResult::none;
  if (scenario == "bootstrap_conversation_combined_before_wake_failure")
    return NativeWakeResult::error;
  const bool hear_wake = mic_opens == 1 ||
      (continuous_conversation() && !installed_conversation() && mic_opens == 3);
  return hear_wake ? NativeWakeResult::detected : NativeWakeResult::none;
}
uint64_t K151PhraseWakePort::loud_ms() const { return 0; }
std::vector<uint8_t> k151_take_picture(i2c_master_bus_handle_t, const std::atomic_bool&) { std::abort(); }
void K151PhraseWakePort::close() {
  if (model_loaded) ++model_stops;
  model_loaded = false;
}

bool K151HttpsVoicePort::post_once(const Request& req, std::string_view,
    const std::function<bool()>& ready, const std::atomic_bool& allowed,
    const std::atomic_bool& stopped, const std::function<bool()>& spend, Reply& out) const {
  assert(!mic_open && !amp_open && ready() && allowed && !stopped && spend() && !spend());
  const std::array expected{httpwire::Endpoint::transcription, httpwire::Endpoint::responses,
                            httpwire::Endpoint::speech};
  const int call_in_turn = calls - 3 * plays - failed_calls;
  assert(call_in_turn >= 0 && call_in_turn < 3 && req.endpoint == expected[call_in_turn]);
  assert(!realtime_conversation() || call_in_turn < 2);
  if (call_in_turn == 0) {
    if (scenario.starts_with("bootstrap_")) {
      const auto ledger = stored_budget(durable_budget);
      const int already_charged = restored_conversation() ? 1 : 0;
      assert(ledger && ledger->count() == static_cast<size_t>(plays + failed_turns + 1 + already_charged));
      assert(nvs_commits == plays + failed_turns + 2 - already_charged + combined_after());
    }
    // The voice, then the short quiet end that conversation mode keeps.
    constexpr size_t voiced = QuestionCapture::kMinVoicedFrames * QuestionCapture::kFrame;
    constexpr size_t kept = QuestionCapture::kKeptEndFrames * QuestionCapture::kFrame;
    assert(req.pcm24k.size() == voiced + kept ||
           (req.pcm24k.size() == voiced && !installed_conversation()));
    for (size_t i = 0; i < req.pcm24k.size(); ++i)
      assert(req.pcm24k[i] == (i >= voiced ? 0 : plays + failed_turns == 0 ? 2000 : 2400));
  }
  // Exactly one prepared agent request per turn, with the previous turn only
  // after it was answered. Trials keep the plain single-question request.
  const bool uses_agent = conversation_case() ? agent_conversation() : scenario.starts_with("bootstrap_") &&
                                                scenario != "bootstrap_one_paid_trial";
  assert(req.prepared_json.empty() == !(uses_agent && call_in_turn == 1));
  if (!req.prepared_json.empty()) {
    const auto contains = [&](std::string_view part) { return req.prepared_json.find(part) != req.prepared_json.npos; };
    assert(contains(req.text) && contains(R"("web_search")") && contains(R"("store":false)"));
    assert(contains(R"("role":"assistant","content":"test reply")") == (plays > 0));
    assert(contains("부르는 말 없이") == (installed_conversation() && plays > 0));
  }
#ifdef STACKCHAN_TEST_REALTIME_WIRE
  assert(realtime_conversation() && call_in_turn < 2 && !setup_usb);
  const std::string_view transcript = agent_memory() ? R"({"text":"내 자리를 기억해 줘"})"
                                                     : R"({"text":"test question"})";
  const std::string_view answer =
      agent_memory() ? R"({"status":"completed","output":[{"type":"message","role":"assistant","content":[{"type":"output_text","text":"{\"speech\":\"test reply\",\"face\":\"happy\",\"memory\":{\"action\":\"remember\",\"text\":\"자리는 창가\",\"number\":0},\"timer\":{\"action\":\"none\",\"seconds\":0},\"volume\":0,\"end_conversation\":false}"}]}]})" :
      agent_conversation() ? R"({"status":"completed","error":null,"output":[{"type":"reasoning","summary":[]},{"type":"web_search_call","status":"completed","action":{"type":"search"}},{"type":"message","role":"assistant","content":[{"type":"output_text","text":"{\"speech\":\"test reply\",\"face\":\"happy\",\"memory\":{\"action\":\"none\",\"text\":\"\",\"number\":0},\"timer\":{\"action\":\"set\",\"seconds\":30},\"volume\":0,\"end_conversation\":false}","annotations":[]}]}]})" :
      R"({"status":"completed","output":[{"type":"message","role":"assistant","content":[{"type":"output_text","text":"test reply"}]}]})";
  assert(call_in_turn == 0 || agent_memory() || req.text == "test question");
  assert(req.model == (call_in_turn == 0 ? "gpt-transcribe" : "gpt-6-luna"));
  const auto wire = call_in_turn == 0 ? transcript : answer;
  out.body.assign(wire.begin(), wire.end());
  ++calls;
#else
  out.body.assign(1, static_cast<uint8_t>(++calls));
#endif
  out.received_ms = static_cast<uint64_t>(now_us / 1'000);
  if (scenario == "bootstrap_conversation_http_404" && calls == 2) {
    out.status = 404;
    return false;
  }
  if (calls == failed_conversation_call()) {
    if (agent_recovery()) { failed_calls = calls; ++failed_turns; }
    return false;
  }
  if (scenario == "revoke_during_stt") consent = false;
  if (scenario == "bootstrap_revoke_storage_at_stt") budget_writes = false;
  if (scenario == kStopDuringRequest[call_in_turn]) display_press();
  return true;
}
#ifndef STACKCHAN_TEST_REALTIME_WIRE
bool K151VoiceDecoder::transcription(std::span<const uint8_t>, std::string& out) {
  out = agent_memory() ? "내 자리를 기억해 줘" : "test question"; return true;
}
bool K151VoiceDecoder::agent_reply(std::span<const uint8_t>, AgentReply& out) {
  out = {};
  out.speech = "test reply";
  out.face = RobotFace::happy;
  if (installed_conversation()) { out.timer = AgentTimerAction::set; out.timer_seconds = 30; }
  if (agent_memory()) { out.action = AgentMemoryAction::remember; out.note = "자리는 창가"; }
  return true;
}
bool K151VoiceDecoder::response_text(std::span<const uint8_t>, std::string& out) {
  out = "test reply"; return true;
}
bool K151VoiceDecoder::speech_pcm(std::span<const uint8_t>, std::vector<int16_t>& out) {
  out.assign(240, 10); return true;
}
bool K151RealtimeSpeechPort::synthesize_once(const VoiceApiRequest& request, std::string_view key,
    const std::function<bool()>& network_ready, const std::atomic_bool& paid,
    const std::atomic_bool& stopped, const std::function<bool()>& spend,
    std::vector<uint8_t>& pcm, uint64_t& completed_ms, bool& model_check) const {
  assert(realtime_conversation() && calls == 3 * plays + failed_calls + 2 && !mic_open && !amp_open);
  assert(request.fixed_path == "/v1/realtime" && request.model == "gpt-realtime-2.1-mini");
  assert(request.voice == "marin" && request.text == "test reply" && request.pcm24k.empty());
  assert(key == "mock-only-credential" && paid && !stopped && network_ready() && spend() && !spend());
  ++calls;
  model_check = scenario == "bootstrap_conversation_ws_403";
  if (calls == failed_conversation_call() && agent_recovery()) { failed_calls = calls; ++failed_turns; }
  if (model_check || calls == failed_conversation_call()) return false;
  pcm = {10, 0};
  completed_ms = static_cast<uint64_t>(now_us / 1'000);
  return true;
}
#endif
}

#ifdef STACKCHAN_TEST_REALTIME_WIRE
extern "C" esp_err_t esp_crt_bundle_attach(void*) { return ESP_OK; }
extern "C" esp_transport_handle_t esp_transport_ssl_init() { return &tls_socket; }
extern "C" esp_transport_handle_t esp_transport_ws_init(esp_transport_handle_t parent) {
  assert(parent == &tls_socket && !speech_connected);
  return &ws_socket;
}
extern "C" void esp_transport_ssl_crt_bundle_attach(esp_transport_handle_t parent,
                                                    esp_err_t (*attach)(void*)) {
  assert(parent == &tls_socket && attach == esp_crt_bundle_attach);
}
extern "C" esp_err_t esp_transport_ws_set_config(esp_transport_handle_t ws,
                                                 const esp_transport_ws_config_t* config) {
  assert(ws == &ws_socket && config->propagate_control_frames);
  assert(std::string_view(config->auth) == "Bearer mock-only-credential");
  assert(std::string_view(config->ws_path) == "/v1/realtime?model=gpt-realtime-2.1-mini");
  return ESP_OK;
}
extern "C" int esp_transport_connect(esp_transport_handle_t ws, const char* host, int port,
                                     int timeout) {
  assert(ws == &ws_socket && std::string_view(host) == "api.openai.com" && port == 443);
  assert(timeout == 6000 && !setup_usb && !mic_open && !amp_open && !speech_connected);
  assert(calls == 3 * plays + failed_calls + 2);
  ++calls;
  speech_connected = true;
  speech_requested = false;
  speech_events_read = 0;
  return scenario == "bootstrap_conversation_ws_403" ? -1 : 0;
}
extern "C" int esp_transport_ws_get_upgrade_request_status(esp_transport_handle_t ws) {
  assert(ws == &ws_socket && speech_connected);
  return scenario == "bootstrap_conversation_ws_403" ? 403 : 101;
}
extern "C" esp_err_t esp_transport_ws_set_auth(esp_transport_handle_t ws, const char* auth) {
  assert(ws == &ws_socket && speech_connected && !auth);
  return ESP_OK;
}
extern "C" int esp_transport_read(esp_transport_handle_t ws, char* out, int size, int timeout) {
  constexpr std::array<std::string_view, 6> events{
      R"({"type":"session.created","session":{"type":"realtime","audio":{"output":{"format":{"type":"audio/pcm","rate":24000}}}}})",
      R"({"type":"conversation.created","conversation":{"id":"conv_a"}})",
      R"({"type":"response.created","response":{"id":"resp_a","status":"in_progress","metadata":{"stackchan":"speech"}}})",
      R"({"type":"response.output_audio.delta","response_id":"resp_a","item_id":"msg_a","output_index":0,"content_index":0,"delta":"CgA="})",
      R"({"type":"response.output_audio.done","response_id":"resp_a","item_id":"msg_a","output_index":0,"content_index":0})",
      R"({"type":"response.done","response":{"id":"resp_a","status":"completed"}})",
  };
  assert(ws == &ws_socket && speech_connected && timeout == 250);
  assert(speech_events_read < events.size());
  assert(speech_requested == (speech_events_read != 0));
  speech_event = events[speech_events_read++];
  if (speech_events_read == 4 && plays == 1)
    speech_event = R"({"type":"response.output_audio.delta","response_id":"resp_a","item_id":"msg_a","output_index":0,"content_index":0,"delta":"FAA="})";
  if (speech_events_read == events.size() && calls == failed_conversation_call() && agent_recovery()) {
    failed_calls = calls;
    ++failed_turns;
  }
  if (speech_events_read == events.size() && calls == failed_conversation_call())
    speech_event = R"({"type":"response.done","response":{"id":"resp_a","status":"incomplete"}})";
  assert(speech_event.size() <= static_cast<size_t>(size));
  std::memcpy(out, speech_event.data(), speech_event.size());
  now_us += 1'000;
  return static_cast<int>(speech_event.size());
}
extern "C" int esp_transport_poll_read(esp_transport_handle_t, int) {
  assert(false && "no control frame in this exchange");
  return -1;
}
extern "C" ws_transport_opcodes_t esp_transport_ws_get_read_opcode(esp_transport_handle_t ws) {
  assert(ws == &ws_socket && speech_connected);
  return WS_TRANSPORT_OPCODES_TEXT;
}
extern "C" int esp_transport_ws_get_read_payload_len(esp_transport_handle_t ws) {
  assert(ws == &ws_socket && speech_connected);
  return static_cast<int>(speech_event.size());
}
extern "C" bool esp_transport_ws_get_fin_flag(esp_transport_handle_t ws) {
  assert(ws == &ws_socket && speech_connected);
  return true;
}
extern "C" int esp_transport_ws_send_raw(esp_transport_handle_t ws, ws_transport_opcodes_t opcode,
                                         const char* data, int size, int timeout) {
  assert(ws == &ws_socket && speech_connected && !speech_requested && speech_events_read == 1);
  assert(opcode == (WS_TRANSPORT_OPCODES_FIN | WS_TRANSPORT_OPCODES_TEXT) && timeout == 1500);
  const std::string_view request(data, size);
  assert(request.find(R"("type":"response.create")") != request.npos);
  assert(request.find(R"("text":"test reply")") != request.npos);
  assert(request.find("test question") == request.npos);
  speech_requested = true;
  return size;
}
extern "C" int esp_transport_close(esp_transport_handle_t ws) {
  assert(ws == &ws_socket && speech_connected);
  speech_connected = false;
  return 0;
}
extern "C" esp_err_t esp_transport_destroy(esp_transport_handle_t port) {
  assert((port == &ws_socket || port == &tls_socket) && !speech_connected);
  return ESP_OK;
}
#endif

// One robot start with settings installed over USB: no head touch, pairing,
// lock code, screen review or second wake word between the two questions.
void exercise_installed() {
  using Phase = K151ConversationOwner::Phase;
  struct Installed final : DeviceProvisionPort {
    unsigned loads = 0;
    ProvisionLoad load(RuntimeSecrets& secrets, DeviceSettings& settings) override {
      ++loads;
      constexpr std::array<uint8_t, 4> ssid{'t', 'e', 's', 't'};
      settings = {true, true, 4};
      return secrets.provision(ssid, "mock-password", "not-a-real-key-test", true,
                               SpeechModel::realtime_mini) ? ProvisionLoad::loaded
                                                           : ProvisionLoad::damaged;
    }
  } installed;
  const bool again = scenario.ends_with("_again");
  if (again) {
    auto ledger = BudgetLedger::fresh();
    assert(ledger.reserve(static_cast<uint64_t>(std::time(nullptr)) - 120, true,
                          [](auto) { return true; }));
    durable_budget = ledger.serialize();
  }
  const auto before = durable_budget;
  board_bus_registered = false;
  auto& robot = K151ConversationOwner::instance();
  MockOwnerRecords records;
  MockOwnerCipher cipher;
  SavedOwnerCredentials saved(records, cipher);
  RuntimeTestUnlock unlock(saved);
  assert(robot.start({true, true}, true, nullptr, &unlock, {}, true, &installed));
  assert(installed.loads == 1 && robot.installed_setup() && !robot.voice_status());
  assert(robot.poll().phase == Phase::cloud_off && !network_starts && !calls);
  assert(robot.request_voice({"gpt-transcribe", "gpt-6-luna", {}, "marin"}, pack, true, true, true,
                             K151VoiceMode::continuous));
  assert(robot.poll().phase == Phase::voice && network_starts == 1 && !review_started_ms);
  assert(!records.commits && !cipher.opens && !cipher.seals && nvs_commits == (again ? 0 : 1));
  if (again) assert(durable_budget == before);
  auto state = robot.poll();
  assert(state.voice == NativeVoiceStep::waiting_network);
  state = robot.poll();
  assert(state.voice == NativeVoiceStep::listening && robot.voice_status() == K151VoiceStatus::listening);
  if (again) {
    display_press();
    assert(robot.poll().phase == Phase::stopped && !board_bus_registered);
    return;
  }
  const auto run_until = [&](NativeVoiceStep wanted, unsigned most) {
    for (unsigned i = 0; i < most && state.voice != wanted; ++i) {
      now_us += 20'000;
      state = robot.poll();
      assert(state.phase == Phase::voice);
    }
    assert(state.voice == wanted);
  };
  run_until(NativeVoiceStep::answered, 400);
  assert(calls == 3 && plays == 1 && mic_opens == 2);
  now_us += 600'000;
  state = robot.poll();
  assert(state.voice == NativeVoiceStep::questioning && mic_opens == 3); // No wake stream.
  assert(voice_status.back() == K151VoiceStatus::follow_up);
  run_until(NativeVoiceStep::answered, 400);
  assert(calls == 6 && plays == 2 && stored_budget(durable_budget)->count() == 2);
  now_us += 600'000;
  state = robot.poll();
  assert(state.voice == NativeVoiceStep::questioning && mic_opens == 4);
  run_until(NativeVoiceStep::cooldown, 450); // Nobody spoke: nothing is sent or charged.
  assert(calls == 6 && stored_budget(durable_budget)->count() == 2 && !mic_open);
  run_until(NativeVoiceStep::listening, 40);
  assert(mic_opens == 5);
  run_until(NativeVoiceStep::alarm, 1500); // 30 s after the second answer.
  assert(alarm_chunks > 100 && calls == 6 && plays == 2 && !amp_open && !mic_open);
  now_us += 20'000;
  state = robot.poll();
  assert(state.voice == NativeVoiceStep::listening && mic_opens == 6 && nvs_commits == 3);
  display_press();
  assert(robot.poll().phase == Phase::stopped && !board_bus_registered && !stop_timer_active);
}

void exercise_conversation() {
  if (installed_conversation()) return exercise_installed();
  using Phase = K151ConversationOwner::Phase;
  auto& conversation = K151ConversationOwner::instance();
  board_bus_registered = false;
  const bool continuous = continuous_conversation();
  const VoiceModelConfig models{"gpt-transcribe", "gpt-6-luna", "ignored-by-owner-setup", "marin"};
  const auto request = [&](bool paid, bool budget) {
    const auto mode = continuous ? K151VoiceMode::continuous : K151VoiceMode::one_paid_turn;
    if (combined_trial()) {
      const K151RebootTrialPlan trial{kCombinedId, [](const ReadValue& read) {
        return read.code == ReadCode::missing && read.bytes.empty();
      }};
      return conversation.request_voice(models, pack, paid, budget, true, mode, trial);
    }
    return conversation.request_voice(models, pack, paid, budget, true, mode);
  };
  MockOwnerRecords records;
  MockOwnerCipher cipher;
  SavedOwnerCredentials saved(records, cipher);
  RuntimeTestUnlock unlock(saved);
  if (restored_conversation()) {
    RuntimeSecrets previous_boot;
    constexpr std::array<uint8_t, 4> ssid{'t', 'e', 's', 't'};
    const auto selected = scenario == "bootstrap_conversation_legacy_settings"
        ? SpeechModel::none : SpeechModel::realtime_mini;
    assert(previous_boot.provision(ssid, "mock-password", "not-a-real-key-test", true, selected));
    assert(saved.save_first(previous_boot, [] { return true; }));
    if (combined_after()) {
      seed_combined_checkpoint();
    } else if (scenario != "bootstrap_conversation_reboot_no_budget") {
      auto ledger = BudgetLedger::fresh();
      assert(ledger.reserve(static_cast<uint64_t>(std::time(nullptr)) - 120, true,
                            [](auto) { return true; }));
      durable_budget = ledger.serialize();
    }
  } else if (initial_saved_conversation()) {
    records.fail_commit = scenario == "bootstrap_conversation_save_failed";
    records.disagree_on_readback = scenario == "bootstrap_conversation_save_readback_mismatch";
    records.before_commit = [] {
      const auto budget = stored_budget(durable_budget);
      assert(budget && budget->count() == 0 && nvs_commits == 1 &&
             stop_timer_active && !network_starts && !setup_usb);
    };
  }
  const auto budget_before_reboot = durable_budget;
  assert(!request(true, true) &&
         conversation.start({true, true}, true,
                            initial_saved_conversation() ? &saved : nullptr,
                            restored_conversation() ? &unlock : nullptr));
  assert(!cipher.opens);
  now_us += 50'000;
  if (restored_conversation()) {
    for (int i = 0; i < 3; ++i) {
      assert(conversation.poll().phase == Phase::setup && !setup_usb &&
             !cipher.opens && !network_starts && !calls);
      now_us += 50'000;
    }
  } else {
    assert(conversation.poll().phase == Phase::setup && setup_usb);
    now_us += 50'000;
  }
  const auto after_setup = conversation.poll();
  if (scenario == "bootstrap_conversation_missing_model" ||
      scenario == "bootstrap_conversation_legacy_settings") {
    assert(after_setup.phase == Phase::model_check && !setup_usb && !network_starts &&
           !nvs_init_calls && !nvs_commits && !review_started_ms && !calls && !mic_opens);
    assert(!request(true, true) && conversation.poll().phase == Phase::model_check);
    assert(records.commits == unsigned(restored_conversation()));
    return;
  }
  assert(after_setup.phase == Phase::cloud_off && !setup_usb);
  assert(cipher.opens == (restored_conversation() ? 1U : 0U));
  if (initial_saved_conversation()) assert(records.commits == 0 && records.data.empty());
  if (restored_conversation() || initial_saved_conversation())
    assert(!conversation.request_voice(models, pack, true, true, false, K151VoiceMode::one_paid_turn));
  assert(!request(false, true) && !request(true, false) && !review_started_ms);
  assert(!calls && !network_starts && !nvs_init_calls);
  assert(request(true, true));
  current_task = &other_task;
  assert(conversation.poll().phase == Phase::fault && !conversation.shutdown() && board_bus_registered);
  current_task = &board_task;
  for (unsigned i = 0; i < 23; ++i) {
    now_us += 50'000;
    assert(conversation.poll().phase == Phase::voice_review && !network_starts && !nvs_init_calls);
  }
  now_us += 50'000;
  const auto started = conversation.poll().phase;
  if (scenario == "bootstrap_conversation_reboot_no_budget" ||
      scenario == "bootstrap_conversation_combined_after_bad_checkpoint" ||
      scenario == "bootstrap_conversation_combined_after_missing_checkpoint" ||
      scenario == "bootstrap_conversation_combined_after_spent") {
    assert(!network_starts && !nvs_commits && !calls && !mic_opens);
    if (combined_after()) {
      assert(started == Phase::showing_trial_result);
      assert(voice_status == std::vector{K151VoiceStatus::checking_budget});
      now_us += 9'999'000;
      assert(conversation.poll().phase == Phase::showing_trial_result);
      now_us += 1'000;
      assert(conversation.poll().phase == Phase::stopped);
    } else {
      assert(started == Phase::fault);
    }
    assert(!board_bus_registered && !stop_timer_active && !setup_usb);
    return;
  }
  if (initial_saved_conversation() && !combined_before()) {
    assert(records.commits == 1 && cipher.seals == 1 && nvs_commits == 1 && !calls && !mic_opens);
    if (records.fail_commit || records.disagree_on_readback) {
      assert(owner_storage_status == K151OwnerStorageStatus::save_unverified);
      assert(started == Phase::showing_trial_result && records.data.empty() == records.fail_commit &&
             !network_starts && board_bus_registered && !stop_timer_active);
      now_us += 29'999'000;
      assert(conversation.poll().phase == Phase::showing_trial_result && board_bus_registered);
      now_us += 1'000;
      assert(conversation.poll().phase == Phase::stopped && !board_bus_registered);
    } else {
      assert(owner_storage_status == K151OwnerStorageStatus::verified && records.reads >= 2);
      assert(started == Phase::voice && !records.data.empty() && network_starts == 1);
      display_press();
      assert(conversation.poll().phase == Phase::stopped && !board_bus_registered &&
             !stop_timer_active && network_stops == 1 && !calls && !mic_opens);
    }
    return;
  }
  assert(started == Phase::voice && network_starts == 1 && !setup_usb);
  if (combined_before()) assert(records.commits == 1 && !records.data.empty() && nvs_commits == 1);
  if (restored_conversation()) {
    const auto previous_budget = stored_budget(durable_budget);
    assert(previous_budget && previous_budget->count() == 1);
    if (combined_after()) {
      const auto before = stored_budget(budget_before_reboot);
      assert(nvs_commits == 1 && before && before->serialize() == previous_budget->serialize());
    } else {
      assert(!nvs_commits && durable_budget == budget_before_reboot);
    }
  }
  assert(conversation.poll().voice == NativeVoiceStep::waiting_network);
  std::vector<K151VoiceStatus> expected_start;
  if (combined_trial()) expected_start.push_back(K151VoiceStatus::checking_budget);
  if (combined_after()) expected_start.push_back(K151VoiceStatus::budget_verified);
  expected_start.push_back(K151VoiceStatus::connecting);
  assert(voice_status == expected_start);
  if (scenario == "bootstrap_conversation_stop") {
    display_press();
    assert(conversation.poll().phase == Phase::stopped && !board_bus_registered &&
           !calls && !mic_opens && !setup_usb);
    return;
  }
  auto state = conversation.poll();
  if (scenario == "bootstrap_conversation_combined_before_wifi_failure") {
    assert(state.phase == Phase::showing_trial_result && state.voice == NativeVoiceStep::stopped);
    assert(voice_status.back() == K151VoiceStatus::connecting && !calls && !mic_opens);
    assert(conversation.shutdown());
    return;
  }
  assert(state.voice == NativeVoiceStep::listening && voice_status.back() == K151VoiceStatus::listening);
  if (scenario == "bootstrap_conversation_combined_before_wake_failure") {
    for (int i = 0; i < 4 && state.phase == Phase::voice; ++i) {
      now_us += 20'000;
      state = conversation.poll();
    }
    assert(state.phase == Phase::showing_trial_result && state.voice == NativeVoiceStep::stopped);
    assert(voice_status.back() == K151VoiceStatus::listening && !calls && mic_opens == 1);
    assert(conversation.shutdown());
    return;
  }
  const auto capture_and_answer = [&] {
    for (int i = 0; i < 4 && state.voice == NativeVoiceStep::listening; ++i) {
      now_us += 20'000;
      state = conversation.poll();
    }
    assert(state.voice == NativeVoiceStep::questioning && voice_status.back() == K151VoiceStatus::awaiting_quiet);
    for (unsigned i = 0; i < 320 && state.voice == NativeVoiceStep::questioning; ++i) {
      now_us += 20'000;
      state = conversation.poll();
      if (i < 24) assert(voice_status.back() == K151VoiceStatus::awaiting_quiet);
      if (i == 24) assert(voice_status.back() == K151VoiceStatus::question);
    }
  };
  capture_and_answer();
  if (scenario == "bootstrap_conversation_combined_before_no_question") {
    assert(state.phase == Phase::voice && state.voice == NativeVoiceStep::cooldown);
    assert(voice_status.back() == K151VoiceStatus::no_question && !calls && !plays);
    assert(nvs_commits == 1 && stored_budget(durable_budget)->count() == 0);
    now_us += 100'000;
    assert(conversation.poll().voice == NativeVoiceStep::cooldown &&
           voice_status.back() == K151VoiceStatus::no_question);
    assert(conversation.shutdown());
    return;
  }
  if (scenario == "bootstrap_conversation_combined_before_playback_failure") {
    assert(state.phase == Phase::showing_trial_result && state.voice == NativeVoiceStep::stopped);
    assert(voice_status.back() == K151VoiceStatus::playing && calls == 3 && !plays && !amp_open);
    assert(conversation.shutdown());
    return;
  }
  if (scenario == "bootstrap_conversation_http_404" ||
      scenario == "bootstrap_conversation_ws_403") {
    const int failed_stage = scenario == "bootstrap_conversation_http_404" ? 2 : 3;
    assert(state.phase == Phase::model_check && state.voice == NativeVoiceStep::model_check);
    assert(calls == failed_stage && !plays && !mic_open && !amp_open);
    assert(board_bus_registered && stop_timer_active && network_starts == 1 && network_stops == 1);
    const auto spent = durable_budget;
    assert(nvs_commits == 2 && stored_budget(spent)->count() == 1);
    now_us += 600'000;
    assert(conversation.poll().phase == Phase::model_check && !request(true, true));
    assert(calls == failed_stage && durable_budget == spent);
    display_press();
    assert(conversation.poll().phase == Phase::stopped && !stop_timer_active);
    return;
  }
  if (scenario == "bootstrap_conversation_stop_during_display") {
    assert(state.phase == Phase::stopped && !calls && !plays && !board_bus_registered);
    assert(voice_status.back() == K151VoiceStatus::transcribing);
    return;
  }
  if (agent_recovery()) {
    // One lost answer is charged, never resent, and only a new wake word resumes.
    const int lost = failed_conversation_call();
    assert(state.phase == Phase::voice && state.voice == NativeVoiceStep::turn_failed);
    assert(voice_status.back() == K151VoiceStatus::turn_failed && calls == lost && !plays);
    assert(stop_timer_active && !mic_open && !amp_open && mic_opens == 2 && network_stops == 0);
    assert(stored_budget(durable_budget)->count() == 1);
    now_us += 1'000'000;
    state = conversation.poll();
    assert(state.voice == NativeVoiceStep::cooldown && !mic_open && calls == lost &&
           voice_status.back() == K151VoiceStatus::turn_failed);
    now_us += 1'600'000;
    state = conversation.poll();
    assert(state.voice == NativeVoiceStep::listening && mic_opens == 3);
    capture_and_answer();
    assert(state.voice == NativeVoiceStep::answered && calls == lost + 3 && plays == 1);
    assert(stored_budget(durable_budget)->count() == 2);
    display_press();
    assert(conversation.poll().phase == Phase::stopped && !mic_open && !board_bus_registered);
    return;
  }
  if (const auto failed_call = failed_conversation_call()) {
    assert(state.phase == Phase::showing_trial_result && state.voice == NativeVoiceStep::stopped);
    const std::array stages{K151VoiceStatus::transcribing, K151VoiceStatus::generating,
                            K151VoiceStatus::synthesizing};
    assert(voice_status.back() == stages[failed_call - 1]);
    assert(calls == failed_call && !plays && !mic_open && !amp_open);
#ifdef STACKCHAN_TEST_REALTIME_WIRE
    assert(!speech_connected && speech_requested);
#endif
    assert(board_bus_registered && lvgl_on && !stop_timer_active && network_stops == 1);
    now_us += combined_trial() ? 9'999'000 : 2'999'000;
    assert(conversation.poll().phase == Phase::showing_trial_result && board_bus_registered);
    now_us += 1'000;
    assert(conversation.poll().phase == Phase::stopped);
    assert(!board_bus_registered && !lvgl_on && calls == failed_call && !request(true, true));
    return;
  }
  assert(state.phase == Phase::voice && state.voice == NativeVoiceStep::answered && calls == 3);
  if (agent_memory()) {
    const auto saved_notes = agent::decode_notes(durable_notes);
    assert(saved_notes && saved_notes->size() == 1 && saved_notes->front().text == "자리는 창가");
    assert(nvs_commits == 3 && stored_budget(durable_budget)->count() == 1);
    // A nearly full partition refuses notes and keeps room for the budget.
    IsolatedNvs port(owner, consent, budget_writes, K151DisplayStop::flag());
    owner = true;
    const auto before = durable_notes;
    const auto next = agent::encode_notes({agent::Note{"가"}});
    assert(port.init_without_erase());
    nvs_free_entries = 40;
    assert(!port.commit(IsolatedNvs::kAgentNotesKey, next) && durable_notes == before);
    assert(!port.commit(IsolatedNvs::kAgentVolumeKey, agent::encode_volume(2)) && durable_volume[0] == 3);
    nvs_free_entries = 300;
    display_press();
    assert(!port.commit(IsolatedNvs::kAgentVolumeKey, agent::encode_volume(2)) && durable_volume[0] == 3);
    assert(!port.commit(IsolatedNvs::kAgentNotesKey, next) && durable_notes == before);
    assert(conversation.poll().phase == Phase::stopped && !board_bus_registered);
    return;
  }
  now_us += 600'000;
  state = conversation.poll();
  if (combined_before()) {
    const bool stopped_at_frame = scenario == "bootstrap_conversation_combined_before_stop_at_frame";
    const bool stopped_at_release =
        scenario == "bootstrap_conversation_combined_before_stop_at_release";
    if (stopped_at_frame || stopped_at_release) {
      assert(state.phase == Phase::stopped && !board_bus_registered && calls == 3);
      assert(!stop_timer_active && network_stops == 1 && nvs_commits == 2 + stopped_at_frame);
      Store store;
      store.budget = durable_budget;
      PersistentGuard after(store, RebootTrialScope{kCombinedId, RebootTrialBoot::after_reboot});
      assert(!after.restore_budget_for_setup(false, [](const auto&) { return true; }));
      return;
    }
    assert(state.phase == Phase::showing_trial_result && state.voice == NativeVoiceStep::reboot_ready);
    assert(voice_status.back() == K151VoiceStatus::reboot_ready && !stop_timer_active);
    assert(!mic_open && !amp_open && !codec_running && !model_loaded && network_stops == 1);
    assert(nvs_commits == 4 && !durable_checkpoint.empty());
    Store store;
    store.budget = durable_budget;
    PersistentGuard next(store, RebootTrialScope{kCombinedId, RebootTrialBoot::after_reboot});
    assert(next.restore_budget_for_setup(false, [](const ReadValue& read) {
      return std::ranges::equal(read.bytes, std::span(durable_checkpoint).subspan(kCombinedId.size()));
    }));
    now_us += 4'000'000;
    assert(conversation.poll().phase == Phase::showing_trial_result && calls == 3);
    now_us += 30'000'000;
    assert(conversation.poll().phase == Phase::trial_complete && !board_bus_registered);
    assert(!request(true, true) && calls == 3 && !setup_usb);
    return;
  }
  if (continuous) {
    assert(state.phase == Phase::voice && state.voice == NativeVoiceStep::listening);
    assert(voice_status.back() == K151VoiceStatus::listening && mic_opens == 3 && mic_open);
    assert(!amp_open && stop_timer_active && calls == 3 && plays == 1);
    capture_and_answer();
    if (scenario == "bootstrap_conversation_reboot_stop_playback" ||
        scenario == "bootstrap_conversation_combined_after") {
      assert(state.phase == Phase::stopped && !board_bus_registered && !stop_timer_active);
      assert(calls == 6 && plays == 2 && !mic_open && !amp_open && network_stops == 1);
      const auto budget_at_stop = durable_budget;
      const auto stopped_budget = stored_budget(budget_at_stop);
      assert(nvs_commits == 2 + combined_after() && stopped_budget && stopped_budget->count() == 3);
      now_us += 600'000;
      assert(conversation.poll().phase == Phase::stopped && calls == 6 && plays == 2);
      assert(!request(true, true) && !setup_usb && durable_budget == budget_at_stop);
      assert(nvs_commits == 2 + combined_after() && network_starts == 1);
      return;
    }
    assert(state.phase == Phase::voice && state.voice == NativeVoiceStep::answered);
    assert(calls == 6 && plays == 2 && !mic_open && !amp_open && !pending_pcm);
    if (scenario == "bootstrap_conversation_combined_after_finish") {
      const auto completed_budget = durable_budget;
      const auto ledger = stored_budget(completed_budget);
      assert(ledger && ledger->count() == 3 && nvs_commits == 3);
      now_us += 600'000;
      state = conversation.poll();
      assert(state.phase == Phase::showing_trial_result &&
             state.voice == NativeVoiceStep::trial_standby);
      assert(voice_status.back() == K151VoiceStatus::trial_finished);
      assert(!mic_open && !amp_open && !model_loaded && !stop_timer_active &&
             network_starts == 1 && network_stops == 1 && mic_opens == 5 && !setup_usb);
      now_us += 4'000'000;
      assert(conversation.poll().phase == Phase::trial_complete && !board_bus_registered);
      assert(!request(true, true) && calls == 6 && plays == 2 && nvs_commits == 3 &&
             durable_budget == completed_budget);
      return;
    }
    assert(nvs_commits == (restored_conversation() ? 2 : 3));
    now_us += 600'000;
    state = conversation.poll();
    assert(state.phase == Phase::voice && state.voice == NativeVoiceStep::budget_wait);
    assert(voice_status.back() == K151VoiceStatus::budget_wait && mic_opens == 4 && !mic_open);
    assert(network_starts == 1 && model_starts == 1 && codec_starts == 1);
    display_press();
    assert(conversation.poll().phase == Phase::stopped && !mic_open && !board_bus_registered);
    assert(calls == 6 && !stop_timer_active && network_stops == 1);
    return;
  }
  assert(mic_opens == 3 && plays == 1 && !pending_pcm && !mic_open && !amp_open);
  if (scenario == "bootstrap_conversation_stop_during_release") {
    assert(state.phase == Phase::stopped && !board_bus_registered && !stop_timer_active);
    assert(voice_status.back() == K151VoiceStatus::returning && calls == 3);
    return;
  }
  if (scenario == "bootstrap_conversation_unverified_release") {
    assert(state.phase == Phase::fault && !conversation.shutdown() && board_bus_registered);
    assert(voice_status.back() == K151VoiceStatus::returning);
    std::_Exit(0); // The real owner task and borrowed board live until reset.
  }
  assert(state.phase == Phase::showing_trial_result && state.voice == NativeVoiceStep::trial_standby);
  const std::vector expected{K151VoiceStatus::connecting, K151VoiceStatus::starting_audio,
      K151VoiceStatus::listening, K151VoiceStatus::awaiting_quiet,
      K151VoiceStatus::question, K151VoiceStatus::recording,
      K151VoiceStatus::transcribing, K151VoiceStatus::generating,
      K151VoiceStatus::synthesizing, K151VoiceStatus::playing,
      K151VoiceStatus::returning, K151VoiceStatus::trial_finished};
  assert(voice_status == expected);
  assert(board_bus_registered && lvgl_on && !stop_timer_active && network_stops == 1);
  now_us += 2'999'000;
  assert(conversation.poll().phase == Phase::showing_trial_result && board_bus_registered);
  now_us += 1'000;
  assert(conversation.poll().phase == Phase::trial_complete);
  assert(!board_bus_registered && !lvgl_on && !stop_timer_active && !request(true, true));
  assert(!head_on && head_starts == unsigned(agent_conversation())); // Not in the single-question trials.
  assert(conversation.poll().phase == Phase::trial_complete && calls == 3 && nvs_commits == 2);
}

void exercise_bootstrap() {
  if (scenario == "bootstrap_scopes_separate") {
    IsolatedNvs enrollment;
    assert(enrollment.init_without_erase());
    enrollment.set_local_write_approval(true);
    const std::array<uint8_t, 1> value{0x28};
    assert(!enrollment.commit("budget", value));
    assert(enrollment.commit("wake_profile", value));
    assert(durable_profile[0] == value[0] && durable_budget.empty() && nvs_commits == 1);
    IsolatedNvs voice(owner, consent, budget_writes, stop);
    assert(voice.init_without_erase());
    assert(!voice.commit("wake_profile", value));
    assert(nvs_write_opens == 1);
    return;
  }

  const bool previous = scenario == "bootstrap_existing";
  if (previous || scenario == "bootstrap_bus_lost_during_restore") {
    auto ledger = BudgetLedger::fresh();
    assert(ledger.reserve(1'795'100'000, true, [](auto) { return true; }));
    durable_budget = ledger.serialize();
  } else if (scenario == "bootstrap_corrupt") {
    durable_budget = {1, 2, 3};
  }
  const auto initial_budget = durable_budget;
  K151HeadTouchOwner touch(owner, stop_source());
  owner = true;
  K151LocalOwnerSetup setup(owner, trusted_input, stop_source());
  const std::array<uint8_t, 4> ssid{'t', 'e', 's', 't'};
  assert(setup.arm(1000) && setup.submit_wifi(ssid, "mock-password", 1000));
  assert(setup.submit_api_key("not-a-real-key-test", 1000));
  if (scenario != "bootstrap_unconfirmed") assert(touch.finish_owner_setup(setup, 1000));
  if (scenario == "bootstrap_no_budget_scope") budget_writes = false;
  i2c_master_bus_t wrong_bus;
  auto board_bus = &menu_bus;
  if (scenario == "bootstrap_missing_bus") board_bus = nullptr;
  if (scenario == "bootstrap_wrong_bus") board_bus = &wrong_bus;
  K151LcdPanel panel(stop_source());
  const bool paid_trial = scenario == "bootstrap_one_paid_trial";
  K151VoiceBootstrap bootstrap(setup, panel, consent, budget_writes, {true, true}, board_bus,
      paid_trial ? K151VoiceMode::one_paid_turn : K151VoiceMode::continuous);
  if (scenario == "bootstrap_manual_stop") {
    bootstrap.stop();
    assert(!setup.ready());
  }
  const bool first_provision = !previous && scenario != "bootstrap_first_denied";
  const auto stop_at = std::ranges::find(kStopDuringRequest, scenario);
  const bool stop_inside_request = stop_at != kStopDuringRequest.end();
  const int stop_stage = static_cast<int>(stop_at - kStopDuringRequest.begin()) + 1;
  const bool turn = paid_trial || stop_inside_request || scenario == "bootstrap_first_turn" ||
                    scenario == "bootstrap_stop_at_reservation" ||
                    scenario == "bootstrap_revoke_storage_at_stt";
  const bool restore_retry = scenario == "bootstrap_display_stop_restore_retry";
  const bool stop_waiting_network =
      restore_retry || scenario == "bootstrap_display_stop_waiting_network";
  const bool preconfigured = scenario == "bootstrap_stop_masks_already_configured";
  const bool accepted = previous || turn || stop_waiting_network || preconfigured ||
                       scenario == "bootstrap_usb_detached";
  assert(bootstrap.start({"stt", "gpt", "tts", "voice"}, pack, first_provision) == accepted);
  assert(durable_profile == std::vector<uint8_t>{0x7b});
  if (!accepted) {
    assert(bootstrap.poll() == NativeVoiceStep::stopped && calls == 0 && codec_starts == 0);
    const bool early = scenario == "bootstrap_unconfirmed" || scenario == "bootstrap_hold" ||
                       scenario == "bootstrap_no_budget_scope" ||
                       scenario == "bootstrap_manual_stop" ||
                       scenario == "bootstrap_missing_bus" || scenario == "bootstrap_wrong_bus" ||
                       scenario == "bootstrap_wrong_stop_binding";
    const bool stop_admission_failed = scenario.starts_with("bootstrap_stop_") &&
                                       scenario != "bootstrap_stop_at_reservation";
    assert(nvs_init_calls == int(!early && !stop_admission_failed));
    assert(!stop_probe && !stop_timer_active && !stop_timer_callback);
    assert(stop_masks == initial_stop_masks);
    if (early) assert(!panel_handoffs && !gpio_configures && !timer_creates);
    if (scenario == "bootstrap_stop_lcd_handoff_refused")
      assert(panel_handoffs == 1 && !stop_probe_closes && !gpio_configures && !timer_creates);
    if (stop_admission_failed) assert(K151DisplayStop::flag() && !setup.ready());
    if (scenario == "bootstrap_stop_probe_busy") assert(stop_probe_closes == 2);
    if (scenario == "bootstrap_stop_arming_restore_retry") assert(restore_failed_once);
    const bool during_wifi = scenario.starts_with("bootstrap_wifi_");
    const bool began_writing = during_wifi || scenario == "bootstrap_commit_error" ||
                              scenario == "bootstrap_readback_error";
    assert(network_starts == int(during_wifi) && network_stops == network_starts);
    assert(nvs_sets == int(began_writing));
    assert(nvs_write_opens == int(began_writing || scenario == "bootstrap_revoked_at_open"));
    if (!began_writing || scenario == "bootstrap_commit_error")
      assert(durable_budget == initial_budget);
    if (!early) {
      assert(!setup.ready());
      assert(!bootstrap.start({"stt", "gpt", "tts", "voice"}, pack, true));
    }
    return;
  }
  assert(nvs_init_calls == 1 && network_starts == 1 && !setup.ready() && stop_timer_active);
  assert(nvs_commits == int(!previous) && codec_starts == 0);
  if (previous) assert(durable_budget == initial_budget);
  if (scenario == "bootstrap_usb_detached") trusted_input = false;
  assert(bootstrap.poll() == NativeVoiceStep::waiting_network);
  if (stop_waiting_network) {
    display_press();
    assert(bootstrap.poll() == NativeVoiceStep::stopped);
    assert(calls == 0 && codec_starts == 0 && model_starts == 0 && network_stops == 1);
    assert(!stop_timer_active && !stop_timer_callback && K151DisplayStop::flag());
    if (restore_retry) {
      assert(restore_failed_once && stop_probe == &stop_expander);
      bootstrap.stop();
    }
    assert(!stop_probe && stop_masks == initial_stop_masks);
    return;
  }
  assert(bootstrap.poll() == NativeVoiceStep::questioning && codec_starts == 1);
  if (turn) {
    const bool stop_at_reservation = scenario == "bootstrap_stop_at_reservation";
    const bool revoke_at_stt = scenario == "bootstrap_revoke_storage_at_stt";
    const bool interrupted = stop_at_reservation || revoke_at_stt || stop_inside_request;
    auto outcome = NativeVoiceStep::questioning;
    for (int i = 0; i < 200 && outcome == NativeVoiceStep::questioning; ++i) {
      now_us += 20'000;
      outcome = bootstrap.poll();
    }
    assert(outcome == (interrupted ? NativeVoiceStep::stopped : NativeVoiceStep::answered));
    const int expected_calls =
        stop_at_reservation ? 0 : revoke_at_stt ? 1 : stop_inside_request ? stop_stage : 3;
    assert(calls == expected_calls &&
           plays == int(!interrupted));
    const auto stored = BudgetLedger::restore(durable_budget);
    assert(nvs_commits == 2 && stored && stored->count() == 1);
    if (interrupted) assert(!stop_timer_active && !stop_timer_callback && K151DisplayStop::flag());
    if (paid_trial) {
      now_us += 100'000;
      assert(bootstrap.poll() == NativeVoiceStep::cooldown && mic_opens == 2);
      now_us += 500'000;
      assert(bootstrap.poll() == NativeVoiceStep::trial_standby);
      assert(mic_opens == 3 && !mic_open && !amp_open);
      assert(bootstrap.poll() == NativeVoiceStep::stopped);
      assert(calls == 3 && plays == 1 && nvs_commits == 2);
    }
  } else {
    budget_writes = false;
    assert(bootstrap.poll() == NativeVoiceStep::stopped);
  }
  bootstrap.stop();
  assert(!stop_timer_active && !stop_timer_callback && K151DisplayStop::flag());
  assert(!stop_probe && stop_masks == initial_stop_masks);
  if (preconfigured) assert(stop_mask_writes == 0);
  assert(!mic_open && !amp_open && codec_stops == 1 && model_stops == 1 && network_stops == 1);
  assert(durable_profile == std::vector<uint8_t>{0x7b});
}

int main(int argc, char** argv) {
  assert(argc == 2);
  scenario = argv[1];
  if (agent_memory()) durable_volume = {3, 252};
  if (head_nvs_case()) {
    constexpr K151HeadInitNvs::ImageIdentity image{7};
    constexpr HeadInitEvidence failure{8, HeadInitOutcome::config_failed,
        {HeadInitConfigPhase::initial_mode, HeadInitConfigIssue::mismatch, 0x09},
        true, {0x00, {}}};
    const bool legacy = scenario == "head_init_nvs_legacy_previous";
    if (legacy) {
      durable_head_init.resize(50);
      std::ranges::copy(std::string_view{"KHD1"}, durable_head_init.begin());
      durable_head_init[4] = 8;
      durable_head_init[36] = 3;
      durable_head_init[40] = 10;
      durable_head_init[41] = 1;
      durable_head_init[45] = 1;
      const uint32_t checksum = crc32(std::span(durable_head_init).first(46));
      for (unsigned i = 0; i < 4; ++i)
        durable_head_init[46 + i] = static_cast<uint8_t>(checksum >> (8 * i));
    }
    if (scenario == "head_init_nvs_corrupt_previous") durable_head_init = {1, 2, 3};
    stop = scenario == "head_init_nvs_stopped";
    K151HeadInitNvs recorder(stop);
    assert(recorder.record(failure, image) == (scenario == "head_init_nvs_verified" || legacy));
    assert(!recorder.record(failure, image)); // One attempt per boot.
    if (scenario == "head_init_nvs_corrupt_previous" || scenario == "head_init_nvs_stopped") {
      assert(!nvs_sets && !nvs_commits);
    } else if (scenario == "head_init_nvs_commit_failed") {
      assert(nvs_sets == 1 && nvs_commits == 1 && durable_head_init.empty());
    } else {
      assert(nvs_sets == 1 && nvs_commits == 1 && durable_head_init.size() == 53);
      assert(std::string_view(reinterpret_cast<const char*>(durable_head_init.data()), 4) == "KHD2");
      assert(std::ranges::equal(image, std::span(durable_head_init).subspan(4, image.size())));
      assert(get32(durable_head_init, 36) == (legacy ? 4U : 1U) && durable_head_init[40] == 8 &&
             durable_head_init[41] == 2 && durable_head_init[42] == 1 &&
             durable_head_init[43] == 2 && durable_head_init[44] == 0x09 && durable_head_init[45] == 1);
      assert(durable_head_init[46] == 1 && durable_head_init[47] == 0 && durable_head_init[48] == 0);
      assert(get32(durable_head_init, 49) == crc32(std::span(durable_head_init).first(49)));
      if (scenario == "head_init_nvs_verified") {
        K151HeadInitNvs after_reset(stop);
        assert(after_reset.record({10, HeadInitOutcome::ready, {}, true, {0x07, 0x07}}, image));
        assert(nvs_sets == 2 && nvs_commits == 2 && get32(durable_head_init, 36) == 2);
        assert(durable_head_init[41] == 1 && durable_head_init[42] == 0);
        assert(durable_head_init[46] == 3 && durable_head_init[47] == 7 && durable_head_init[48] == 7);
      }
    }
    assert(durable_budget.empty() && durable_owner_setup.empty() && !network_starts && !calls);
    return 0;
  }
  if (startup_nvs_case()) {
    constexpr std::array<uint8_t, 32> trial_id{1};
    K151SetupStartupNvs recorder(stop, trial_id);
    recorder.record({});
    recorder.record({});
    assert(nvs_commits == 1 && nvs_sets == 1);
    if (scenario == "setup_startup_nvs_failed") {
      recorder.record({SetupStartupLcd::ready_for_touch});
      assert(durable_startup.empty() && nvs_commits == 1);
      return 0;
    }
    for (unsigned i = 0; i < 60; ++i) {
      const auto stage = i % 2 == 0 ? SetupStartupLcd::keep_head_clear
                                    : SetupStartupLcd::ready_for_touch;
      recorder.record({stage});
    }
    assert(nvs_commits == 21 && durable_startup[38] == 0);
    recorder.record({SetupStartupLcd::hold_accepted_lift, SetupHelloQueue::uncertain});
    recorder.record({SetupStartupLcd::hold_accepted_lift, SetupHelloQueue::queued});
    recorder.record({SetupStartupLcd::hello_queued, SetupHelloQueue::queued});
    assert(nvs_commits == 24 && durable_startup.size() == 43);
    assert(std::string_view(reinterpret_cast<const char*>(durable_startup.data()), 4) == "KSD1");
    assert(std::equal(trial_id.begin(), trial_id.end(), durable_startup.begin() + 4));
    assert(durable_startup[36] == 6 && durable_startup[37] == 3 && durable_startup[38] == 1);
    assert(get32(durable_startup, 39) == crc32(std::span(durable_startup).first(39)));
    const auto saved = durable_startup;
    K151SetupStartupNvs second_boot(stop, trial_id);
    second_boot.record({});
    stop = true;
    K151SetupStartupNvs stopped_record(stop, trial_id);
    stopped_record.record({});
    assert(nvs_commits == 24 && durable_startup == saved && durable_budget.empty());
    return 0;
  }
  if (code_nvs_case()) {
    K151OwnerCodeNvs storage(stop);
    const K151OwnerCodeNvs::Salt salt{123};
    assert(!storage.prepare_salt(salt) && storage.inspect() == ReadCode::missing);
    assert(storage.prepare_salt(salt) && !storage.prepare_salt(salt));
    MockOwnerCipher cipher;
    SavedOwnerCredentials saved(storage, cipher);
    RuntimeSecrets before;
    constexpr std::array<uint8_t, 4> ssid{'t', 'e', 's', 't'};
    assert(before.provision(ssid, "mock-password", "not-a-real-key-test", true));
    stop_owner_at_open = true;
    assert(!saved.save_first(before, [] { return !stop.load(); }) && !nvs_sets);
    stop = false;
    stop_owner_at_open = false;
    assert(saved.save_first(before, [] { return !stop.load(); }) && nvs_commits == 1);
    assert(durable_owner_setup[0] == 'K' && durable_owner_setup[3] == '2' &&
           durable_owner_setup[4] == salt[0]);
    K151OwnerCodeNvs reboot(stop);
    assert(reboot.inspect() == ReadCode::found && reboot.salt() == salt);
    RuntimeSecrets after;
    SavedOwnerCredentials restored(reboot, cipher);
    assert(restored.restore(after) == SavedSetupLoad::restored && after.api_key() == before.api_key());
    durable_owner_setup[4] ^= 1;
    RuntimeSecrets corrupted;
    assert(restored.restore(corrupted) == SavedSetupLoad::unusable && !corrupted.valid());
    durable_owner_setup[0] ^= 1;
    K151OwnerCodeNvs malformed(stop);
    assert(malformed.inspect() == ReadCode::failure && !malformed.prepare_salt(salt));
    assert(nvs_commits == 1 && durable_budget.empty());
    return 0;
  }
  if (scenario == "owner_nvs") {
    K151SavedOwnerNvs storage(stop);
    MockOwnerCipher cipher;
    SavedOwnerCredentials saved(storage, cipher);
    RuntimeSecrets synthetic;
    constexpr std::array<uint8_t, 4> ssid{'t', 'e', 's', 't'};
    assert(synthetic.provision(ssid, "mock-password", "not-a-real-key-test", true));
    assert(storage.read("budget", 351).code == ReadCode::failure && !nvs_init_calls);
    assert(storage.read("owner_cfg_v1", 350).code == ReadCode::failure && !nvs_init_calls);
    const std::array<uint8_t, 351> unframed{};
    assert(!storage.commit("owner_cfg_v1", unframed) && !nvs_init_calls && !nvs_sets);
    stop_owner_at_open = true;
    assert(!saved.save_first(synthetic, [] { return !stop.load(); }) && !nvs_sets && !nvs_commits);
    stop = false;
    stop_owner_at_open = false;
    refuse_owner_commit = true;
    assert(!saved.save_first(synthetic, [] { return !stop.load(); }) && !nvs_commits);
    refuse_owner_commit = false;
    assert(saved.save_first(synthetic, [] { return !stop.load(); }) && nvs_commits == 1);
    assert(!storage.commit("owner_cfg_v1", durable_owner_setup) && nvs_commits == 1);
    K151SavedOwnerNvs rebooted_storage(stop);
    SavedOwnerCredentials rebooted(rebooted_storage, cipher);
    RuntimeSecrets restored;
    assert(rebooted.restore(restored) == SavedSetupLoad::restored);
    assert(restored.api_key() == synthetic.api_key());
    stop = true;
    assert(rebooted_storage.read("owner_cfg_v1", 351).code == ReadCode::failure);
    assert(durable_budget.empty() && durable_profile == std::vector<uint8_t>{0x7b});
    return 0;
  }
  if (scenario == "bootstrap_stop_masks_already_configured") stop_masks = {0xff, 0xfb};
  initial_stop_masks = stop_masks;
  if (conversation_case()) {
    exercise_conversation();
    return 0;
  }
  if (scenario.starts_with("bootstrap_")) {
    exercise_bootstrap();
    return 0;
  }
  Store store;
  PersistentGuard ledger(store);
  assert(scenario == "no_budget" || ledger.provision_budget(true));
  K151WifiTimePort network;
  assert(network.start(true, true, {}, {}, {}, stop));
  if (scenario == "no_consent") consent = false;
  if (scenario == "not_owner") owner = false;
  if (scenario == "stop_before_start") stop = true;
  K151VoiceRuntime runtime(ledger, network, owner, consent, budget_writes, stop,
                           {scenario != "wrong_board", true}, &menu_bus);
  const VoiceModelConfig models{"stt", "gpt", "tts", "voice"};
  if (scenario == "hold_build" || scenario == "not_owner" ||
      scenario == "no_consent" || scenario == "wrong_board" || scenario == "no_budget" || stop) {
    assert(!runtime.start(models, pack));
    assert(runtime.poll() == NativeVoiceStep::stopped);
    assert(network.active() && network_polls == 0 && codec_starts == 0);
    return 0;
  }
  assert(runtime.start(models, pack));
  assert(network_polls == 0 && codec_starts == 0);
  if (scenario == "network_failure" || scenario == "revoke_during_poll") {
    assert(runtime.poll() == NativeVoiceStep::stopped);
    assert(network_stops == 1 && codec_starts == 0);
    return 0;
  }
  assert(runtime.poll() == NativeVoiceStep::waiting_network);
  assert(network_polls == 1 && codec_starts == 0 && !model_loaded);
  if (scenario == "stop_waiting") stop = true;
  if (scenario == "bus_lost_waiting") board_bus_registered = false;
  const bool revoke_stt = scenario == "revoke_during_stt";
  if (scenario != "end_to_end" && !revoke_stt) {
    assert(runtime.poll() == NativeVoiceStep::stopped);
    assert(runtime.poll() == NativeVoiceStep::stopped && !runtime.start(models, pack));
    assert(network_stops == 1 && !mic_open && !amp_open && calls == 0);
    if (scenario == "bus_lost_waiting") assert(codec_starts == 0 && model_starts == 0);
    const bool expected_codec = scenario != "stop_waiting" && scenario != "codec_failure" &&
                                scenario != "bus_lost_waiting";
    assert(codec_stops == int(expected_codec));
    assert(model_stops == int(scenario == "stop_during_model" || scenario == "low_heap_after_model"));
    return 0;
  }
  assert(runtime.poll() == NativeVoiceStep::questioning);
  for (int i = 0; i < 200; ++i) {
    now_us += 20'000;
    const auto state = runtime.poll();
    if (revoke_stt && state == NativeVoiceStep::stopped) {
      assert(calls == 1 && plays == 0 && ledger.reserved_conversations() == 1);
      assert(!mic_open && !amp_open && codec_stops == 1 && model_stops == 1 && network_stops == 1);
      return 0;
    }
    if (state == NativeVoiceStep::answered) break;
    assert(state == NativeVoiceStep::questioning);
  }
  assert(calls == 3 && plays == 1 && ledger.reserved_conversations() == 1);
  assert(!mic_open && !amp_open && !pending_pcm);
  now_us += 600'000;
  assert(runtime.poll() == NativeVoiceStep::listening && mic_opens == 3);
  stop = true;
  assert(runtime.poll() == NativeVoiceStep::stopped);
  assert(!mic_open && codec_stops == 1 && model_stops == 1 && network_stops == 1);
}
