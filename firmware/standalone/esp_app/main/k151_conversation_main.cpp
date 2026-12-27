// SPDX-License-Identifier: MIT
// The separate K151 conversation build. The default HOLD uses app_main.cpp.
#include "k151_camera.hpp"
#include "k151_lan_diag.hpp"
#include "k151_lan_update.hpp"
#include "k151_conversation_owner.hpp"
#include "k151_conversation_policy.hpp"
#include "k151_owner_credential_cipher.hpp"
#include "k151_owner_hmac.hpp"
#include "k151_owner_code.hpp"
#include "k151_device_provision.hpp"
#include "k151_display_stop.hpp"
#include "end_trace.hpp"
#include "over_trace.hpp"
#include "talk_first.hpp"
#include "turn_trace.hpp"
#include "live_health.hpp"
#include "k151_connection_note.hpp"
#include "nvs_port.hpp"
#include "k151_scps_usb.hpp"
#include "audio_wipe.hpp"
#include "head_terminal_report.hpp"
#include "board_evidence.hpp"
#include "k151_board_bus.hpp"
#include "robot_name.hpp"
#include "touch_again.hpp"

#include <driver/usb_serial_jtag.h>
#include <bootloader_random.h>
#include <esp_app_desc.h>
#include <esp_chip_info.h>
#include <esp_flash.h>
#include <esp_flash_encrypt.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_psram.h>
#include <esp_secure_boot.h>
#include <esp_attr.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <psa/crypto.h>
#include <atomic>
#include <utility>

#include <cstdio>
#include <cstring>
#ifndef STACKCHAN_K151_CONVERSATION_SETUP_PROBE
extern const std::uint8_t model_start[] asm("_binary_phrases_bin_start");
extern const std::uint8_t model_end[] asm("_binary_phrases_bin_end");
#endif

namespace stackchan::standalone {
namespace {
constexpr char kTag[] = "SC_K151_BOOT";
bool armed = false; // Only the pinned app task changes or uses this gate.

K151ConversationBootFacts observe_boot(const K151ConversationPolicy& policy) {
  K151ConversationBootFacts facts;
  esp_chip_info_t chip{};
  esp_chip_info(&chip);
  facts.esp32s3 = chip.model == CHIP_ESP32S3;
  facts.chip_revision = chip.revision;
  if (!facts.esp32s3 || facts.chip_revision != 2) return facts;
  std::array<std::uint8_t, 6> mac{};
  std::size_t written = 0;
  const bool identity_read = esp_efuse_mac_get_default(mac.data()) == ESP_OK &&
      std::ranges::any_of(mac, [](auto value) { return value != 0; }) &&
      psa_crypto_init() == PSA_SUCCESS &&
      psa_hash_compute(PSA_ALG_SHA_256, mac.data(), mac.size(), facts.factory_identity_sha256.data(),
                       facts.factory_identity_sha256.size(), &written) == PSA_SUCCESS &&
      written == facts.factory_identity_sha256.size();
  wipe_audio_bytes(mac);
  if (!identity_read) {
    facts.factory_identity_sha256.fill(0);
    return facts;
  }
  const auto* app = esp_ota_get_running_partition();
  if (app) {
    facts.ota1 = app->type == ESP_PARTITION_TYPE_APP &&
                 app->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1;
#ifdef STACKCHAN_K151_LAN_UPDATE
    facts.ota0 = app->type == ESP_PARTITION_TYPE_APP &&
                 app->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0 && !app->encrypted;
#endif
    facts.slot_offset = app->address;
    facts.slot_bytes = app->size;
  }
  const auto* nvs = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                             ESP_PARTITION_SUBTYPE_DATA_NVS, "nvs");
  if (nvs) {
    facts.nvs_offset = nvs->address;
    facts.nvs_bytes = nvs->size;
  }
  facts.psram_ready = esp_psram_is_initialized();
  facts.security_matches = nvs && !nvs->encrypted && !esp_flash_encryption_enabled() &&
                           !esp_secure_boot_enabled();
  facts.reversible_unlock_verified = facts.security_matches && app && !app->encrypted &&
                                     K151OwnerCode::available();
  if (nvs && !nvs->encrypted && app && app->encrypted &&
      policy.owner_hmac_slot && K151OwnerHmac::available(*policy.owner_hmac_slot))
    facts.protected_owner_hmac_slot = policy.owner_hmac_slot;
  if (esp_flash_get_physical_size(esp_flash_default_chip, &facts.flash_bytes) != ESP_OK)
    facts.flash_bytes = 0;
  return facts;
}

void report_terminal_usb(const void* data, size_t size, unsigned repeats = 40) {
  // Only publish the same fixed verdict so the PC can open the port after boot.
  // This driver never reads, sends a handshake, or accesses credentials.
  usb_serial_jtag_driver_config_t config{};
  config.rx_buffer_size = 128;
  config.tx_buffer_size = 256;
  if (usb_serial_jtag_is_driver_installed() || usb_serial_jtag_driver_install(&config) != ESP_OK)
    return;
  for (unsigned repeat = 0; repeat < repeats; ++repeat) {
    const int written = usb_serial_jtag_write_bytes(data, size, pdMS_TO_TICKS(25));
    if (written != 0 && written != static_cast<int>(size)) break;
    vTaskDelay(pdMS_TO_TICKS(250));
  }
  (void)usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(25));
  (void)usb_serial_jtag_driver_uninstall();
}

class SetupEntropy final {
 public:
  explicit SetupEntropy(bool enabled) : enabled_(enabled) {
    if (enabled_) bootloader_random_enable();
  }
  ~SetupEntropy() { finish(); }
  void finish() {
    if (!enabled_) return;
    bootloader_random_disable();
    enabled_ = false;
  }

 private:
  bool enabled_;
};

#ifdef STACKCHAN_K151_CONVERSATION_SETUP_PROBE
#ifndef STACKCHAN_K151_HEAD_INIT_DIAGNOSTIC
enum class ProbeTx : unsigned { skipped, unconfirmed, drained };

void report_setup_startup(K151ConversationBootStage boot, K151OwnerSession::StartupStage setup,
                          bool released, ProbeTx tx) {
  char line[96];
  const int size = std::snprintf(line, sizeof(line), "\nK151_SETUP_STARTUP_PROBE_V2 %u %u %u %u\n",
                                 unsigned(boot), unsigned(setup), unsigned(released), unsigned(tx));
  if (size > 0 && size < int(sizeof(line))) report_terminal_usb(line, size);
}
#endif
#else
void report_early_setup_failure(scpswire::SetupFailure failure) {
  const std::array code{static_cast<uint8_t>(failure)};
  const auto frame = scpswire::encode(scpswire::Op::local_setup_fault, code);
  if (frame) report_terminal_usb(frame->data(), frame->size());
}

// Fixed status numbers only, so the PC can confirm the robot is running
// without anyone reading its screen. Never settings, speech or answers.
class RunReport final {
 public:
  ~RunReport() { stop(); }
  void start() {
    usb_serial_jtag_driver_config_t config{};
    config.rx_buffer_size = 128;
    config.tx_buffer_size = 1024;
    running_ = !usb_serial_jtag_is_driver_installed() &&
               usb_serial_jtag_driver_install(&config) == ESP_OK;
  }
  void update(K151ConversationOwner::Phase phase, std::optional<K151VoiceStatus> status) {
    const auto now = esp_timer_get_time();
    const unsigned stage = unsigned(phase), shown = status ? unsigned(*status) + 1 : 0;
    const bool changed = stage != stage_ || shown != shown_;
    if (running_) {
      if (live_log_ready && (status == K151VoiceStatus::listening || status == K151VoiceStatus::budget_wait))
        read_log_request(now);
      report_name();
      report_look();
      report_over();
      report_first();
    }
    if (!running_ || (!changed && now - sent_us_ < 2'000'000)) return;
    stage_ = stage;
    shown_ = shown;
    sent_us_ = now;
    // Repeated with every line: the port may be away when a question ends.
    if (status == K151VoiceStatus::listening || status == K151VoiceStatus::follow_up)
      start_link_probe();
    if (const auto turn = TurnTrace::turn(); turn != std::exchange(turn_, turn)) note_link_after_turn();
    if (TurnTrace::turn() != 0) report_turn();
    char line[48];
    const int size = std::snprintf(line, sizeof(line), "\nK151_RUN_V1 %u %u\n", stage, shown);
    // Zero wait: without a reader the driver buffer fills and lines are lost.
    if (size > 0 && size < int(sizeof(line))) (void)usb_serial_jtag_write_bytes(line, size, 0);
  }
  void stop() {
    if (std::exchange(running_, false)) (void)usb_serial_jtag_driver_uninstall();
  }

 private:
  // No operation other than reading the bounded numeric snapshot. Zero wait
  // even if the USB cable disappears. The provisioning driver is closed here.
  void read_log_request(int64_t now) {
    char bytes[32];
    const int n = usb_serial_jtag_read_bytes(bytes, sizeof(bytes), 0);
    for (int i = 0; i < n; ++i) {
      if (!live_log.feed(bytes[i]) || now - log_at_ < 1000000) continue;
      log_at_ = now;
      char line[768];
      if (const auto len = live_log.format(line)) (void)usb_serial_jtag_write_bytes(line, len, 0);
#ifdef STACKCHAN_K151_LAN_DIAG
      // Optional direct address for the local laptop if the AP blocks discovery.
      const int size = std::snprintf(line, sizeof(line), "\nK151_LAN_V1 %u\n", unsigned(lan::station_ip()));
      if (size > 0 && size < int(sizeof(line))) (void)usb_serial_jtag_write_bytes(line, size, 0);
#endif
    }
  }
  int64_t log_at_ = 0;
  void report_name() {
    const auto heard = NameScores::heard.load(), near = NameScores::near.load();
    if (heard + near == name_seen_) return;
    name_seen_ = heard + near;
    char line[64];
    const int size = std::snprintf(line, sizeof(line), "\nK151_NAME_V1 %u %u %u %u\n", unsigned(heard),
                                   unsigned(near), unsigned(NameScores::last.load()),
                                   unsigned(K151CodecPort::lost_blocks()));
    if (size > 0 && size < int(sizeof(line))) (void)usb_serial_jtag_write_bytes(line, size, 0);
  }
  // Whether the camera worked and how light it was. Never the picture.
  void report_look() {
    const auto attempt = LookTrace::attempts.load();
    if (attempt == look_seen_) return;
    look_seen_ = attempt;
    const auto took = LookTrace::took_ms.load();
    char line[96];
    const int size = std::snprintf(line, sizeof(line), "\nK151_LOOK_V1 %u %u %u %u %u %u %u %u\n",
                                   unsigned(LookTrace::step.load()), unsigned(took),
                                   unsigned(LookTrace::frames.load()), unsigned(LookTrace::bright.load()),
                                   unsigned(LookTrace::spread.load()), unsigned(LookTrace::blue.load()),
                                   unsigned(LookTrace::red.load()), unsigned(LookTrace::bytes.load()));
    if (size > 0 && size < int(sizeof(line))) (void)usb_serial_jtag_write_bytes(line, size, 0);
  }
  // How the microphone did while the robot spoke. Levels only, never sound.
  void report_over() {
    const auto answer = OverTrace::get(OverTrace::Part::answer);
    if (answer == over_seen_ || !OverTrace::get(OverTrace::Part::blocks)) return;
    over_seen_ = answer;
    char line[200] = "\nK151_OVER_V1";
    size_t used = std::strlen(line);
    for (const auto value : OverTrace::read()) {
      const int size = std::snprintf(line + used, sizeof(line) - used, " %u", unsigned(value));
      if (size <= 0 || size_t(size) + 2 > sizeof(line) - used) return;
      used += size_t(size);
    }
    line[used++] = '\n';
    (void)usb_serial_jtag_write_bytes(line, used, 0);
  }
  // What the robot knows about people nearby, before it speaks first. Times only.
  void report_first() {
    const auto now = esp_timer_get_time();
    const auto loud = TalkFirst::seen_loud.load();
    if (loud == first_seen_ || now - first_at_ < 5'000'000) return;
    first_seen_ = loud;
    first_at_ = now;
    char line[64];
    const int size = std::snprintf(line, sizeof(line), "\nK151_FIRST_V1 %u %u %u\n", unsigned(TalkFirst::seen_wanted.load()),
                                   unsigned(loud), unsigned(TalkFirst::seen_quiet.load()));
    if (size > 0 && size < int(sizeof(line))) (void)usb_serial_jtag_write_bytes(line, size, 0);
  }
  // The latest question: how far it got and where it first failed.
  static void report_turn() {
    char line[900] = "\nK151_TURN_V2";
    size_t used = std::strlen(line);
    const auto add = [&](uint32_t value) {
      const int size = std::snprintf(line + used, sizeof(line) - used, " %u", unsigned(value));
      if (size <= 0 || size_t(size) + 2 > sizeof(line) - used) return false;
      used += size_t(size);
      return true;
    };
    for (const auto value : TurnTrace::read()) if (!add(value)) return;
    for (const char* text = "\nK151_OPEN_V1"; *text; ++text) {
      if (used + 2 > sizeof(line)) return;
      line[used++] = *text;
    }
    for (const auto& value : OpenTrace::level) if (!add(value.load())) return;
    if (!add(OpenTrace::arrived.load()) || !add(OpenTrace::arriving.load())) return;
    for (const auto& value : OpenTrace::link) if (!add(value.load())) return;
    for (const auto* value : {&OpenTrace::calls, &OpenTrace::dropped, &OpenTrace::unasked, &OpenTrace::busy})
      if (!add(value->load())) return;
    line[used++] = '\n';
    (void)usb_serial_jtag_write_bytes(line, used, 0);
  }

  bool running_ = false;
  unsigned stage_ = ~0U, shown_ = ~0U;
  std::uint32_t turn_ = 0, name_seen_ = 0, look_seen_ = 0, over_seen_ = 0, first_seen_ = 0;
  std::int64_t first_at_ = 0;
  int64_t sent_us_ = 0;
};

// Survives a software restart, not a power cycle. Only slows repeated starts.
constexpr std::uint32_t kRestartMagic = 0x53435253;
RTC_NOINIT_ATTR std::uint32_t restart_magic;
RTC_NOINIT_ATTR std::uint32_t restart_count;

// A lost Wi-Fi link or time sync ends the session. With installed settings the
// robot starts again by itself. A restart never sends a question. The physical
// STOP keeps the robot off until the owner touches the screen again.
// Ten seconds of the same line, so a PC that reopens the port still sees it.
void report_end(bool released) {
  const auto code = EndTrace::read();
  char line[144];
  const int size = std::snprintf(line, sizeof(line),
      "\nK151_END_V1 %u %u %u %u %u %u %u %u %u %u %u\n", unsigned(released),
      unsigned(K151DisplayStop::pressed()), unsigned(code[0]), unsigned(code[1]),
      unsigned(code[2]), unsigned(code[3]), unsigned(code[4]), unsigned(code[5]),
      unsigned(code[6]), unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
      unsigned(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
  // After a touch the owner may want the robot back at once.
  if (size > 0 && size < int(sizeof(line)))
    report_terminal_usb(line, size, K151DisplayStop::pressed() ? 4 : 40);
}

[[noreturn]] void restart_after_failure() {
  if (restart_magic != kRestartMagic) restart_count = 0;
  restart_magic = kRestartMagic;
  const auto count = restart_count;
  if (restart_count < 1000) ++restart_count;
  // The end report has already taken about ten seconds.
  const unsigned wait_seconds = count < 3 ? 1 : count < 10 ? 60 : 300;
  ESP_LOGW(kTag, "K151 session ended; restarting in %u s", wait_seconds);
  vTaskDelay(pdMS_TO_TICKS(wait_seconds * 1000));
  esp_restart();
}

// A loop that hangs would leave a robot that looks awake and never answers.
std::atomic<std::uint32_t> main_loop_rounds{0};
LoopWatch loop_watch;
esp_timer_handle_t loop_timer = nullptr;

void watch_main_loop() {
  esp_timer_create_args_t config{};
  config.callback = [](void*) {
    if (loop_watch.stuck(main_loop_rounds.load())) esp_restart();
  };
  config.dispatch_method = ESP_TIMER_TASK;
  config.name = "loop_watch";
  config.skip_unhandled_events = true;
  if (esp_timer_create(&config, &loop_timer) == ESP_OK)
    (void)esp_timer_start_periodic(loop_timer, LoopWatch::kCheckSeconds * 1'000'000ULL);
}
void unwatch_main_loop() {
  if (loop_timer) (void)esp_timer_stop(loop_timer);
}

// The owner touched the screen to stop. Everything is released and the screen is
// dark. A second touch starts the robot again; nothing else does.
[[noreturn]] void wait_for_second_touch() {
  i2c_master_bus_handle_t bus = nullptr;
  i2c_master_dev_handle_t touch = nullptr;
  i2c_device_config_t device{};
  device.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  device.device_address = k151::kProbeAddresses[k151::index(k151::Device::touch_ft6336)];
  device.scl_speed_hz = 100'000;
  const bool sensor = k151::open_board_bus(bus) &&
      i2c_master_bus_add_device(bus, &device, &touch) == ESP_OK;
  TouchAgain again;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(TouchAgain::kSampleMs));
    constexpr std::uint8_t reg = 0x02;
    std::uint8_t contacts{};
    const bool read = sensor &&
        i2c_master_transmit_receive(touch, &reg, 1, &contacts, 1, 30) == ESP_OK;
    if (again.sample(read ? contacts & 0x0f : -1)) esp_restart();
  }
}

bool run_conversation(const K151AdmittedConversation& approval,
                      std::span<const std::uint8_t, 32> board) {
  SetupStartupObserver observe_startup;
#ifdef STACKCHAN_K151_REBOOT_SETUP_EVIDENCE
  if (approval.mode != K151ConversationBuildMode::reboot_trial || !approval.reboot_trial_id)
    return true; // Diagnostic mode cannot start any other conversation scope.
  ESP_LOGI(kTag, "%s", "K151_SETUP_STARTUP_NVS_V1");
  K151SetupStartupNvs startup(K151DisplayStop::flag(), *approval.reboot_trial_id);
  observe_startup = [&startup](SetupStartupEvidence evidence) { startup.record(evidence); };
#endif
  const auto bytes = reinterpret_cast<std::uintptr_t>(model_end) -
                     reinterpret_cast<std::uintptr_t>(model_start);
  const std::span<const std::uint8_t> pack(model_start, bytes);
  SavedOwnerCredentials* saved = nullptr;
  OwnerUnlockPort* unlock = nullptr;
  if (approval.owner_hmac_slot) {
    static K151SavedOwnerNvs storage(K151DisplayStop::flag());
    static K151OwnerHmac cipher(*approval.owner_hmac_slot);
    static SavedOwnerCredentials credentials(storage, cipher);
    saved = &credentials;
  } else if (approval.reversible_owner_unlock) {
    static K151OwnerCode credentials(K151DisplayStop::flag());
    unlock = &credentials;
  }
  // The initial USB handshake can generate ephemeral keys before Wi-Fi.
  SetupEntropy entropy(saved || unlock);
  auto& owner = K151ConversationOwner::instance();
  const bool continuous_setup = approval.mode == K151ConversationBuildMode::continuous &&
                                approval.reversible_owner_unlock;
  static K151DeviceProvision provision(board);
  if (!owner.start(approval.audio, approval.physical_lcd_verified, saved, unlock,
                   std::move(observe_startup), continuous_setup,
                   continuous_setup ? &provision : nullptr)) {
    // A startup fault can be reported only after the setup hardware is released.
    return owner.shutdown() && owner.early_setup_failure().has_value();
  }

  using Phase = K151ConversationOwner::Phase;
  RunReport report;
  if (owner.installed_setup()) {
    report.start();
    watch_main_loop();
  }
  std::int64_t operating_since_us = 0, network_seen_us = esp_timer_get_time();
  constexpr std::int64_t kNetworkRestartUs = 15LL * 60 * 1'000'000;
  for (;;) {
    const auto progress = owner.poll();
    main_loop_rounds.fetch_add(1);
    report.update(progress.phase, owner.voice_status());
    // Only a minute of real operation ends the slower restart steps.
    if (progress.phase == Phase::voice && progress.voice != NativeVoiceStep::waiting_network) {
      if (operating_since_us == 0) operating_since_us = esp_timer_get_time();
      if (esp_timer_get_time() - operating_since_us > 60'000'000) restart_count = 0;
    }
    if (progress.phase != Phase::voice || progress.voice != NativeVoiceStep::waiting_network)
      network_seen_us = esp_timer_get_time();
    // Attempts are repeated all the time. A driver that stays stuck needs a restart.
    else if (esp_timer_get_time() - network_seen_us > kNetworkRestartUs) break;
    if (progress.phase != Phase::setup) entropy.finish();
    if (progress.phase == Phase::cloud_off) {
      const auto mode = approval.mode == K151ConversationBuildMode::one_paid_turn
                        ? K151VoiceMode::one_paid_turn : K151VoiceMode::continuous;
      std::optional<K151RebootTrialPlan> reboot_trial;
      if (approval.reboot_trial_id)
        reboot_trial = K151RebootTrialPlan{*approval.reboot_trial_id, k151_local_trial_budget_matches};
      if (!owner.request_voice({"gpt-transcribe", "gpt-6-luna", {}, "marin"},
                               pack, approval.paid_scope_approved,
                               approval.budget_scope_approved, approval.allow_first_budget, mode,
                               std::move(reboot_trial))) {
        ESP_LOGE(kTag, "K151 local review could not start");
        break;
      }
    } else if (progress.phase == Phase::trial_complete || progress.phase == Phase::stopped ||
               progress.phase == Phase::fault) {
      if (progress.phase == Phase::fault) ESP_LOGE(kTag, "K151 operating loop stopped on fault");
      break;
    }
    // One tick at 1 kHz. No delay replaces the existing capture deadlines or
    // the independent GPIO STOP monitor during synchronous network/playback.
    vTaskDelay(1);
  }
  return owner.shutdown();
}
#endif
} // namespace

bool k151_conversation_boot_armed() { return armed; }

} // namespace stackchan::standalone

extern "C" void app_main() {
  using namespace stackchan::standalone;
#ifdef STACKCHAN_K151_LAN_UPDATE
  lan::update::boot();
#endif
#if defined(STACKCHAN_K151_CONVERSATION_SETUP_PROBE)
  const auto& policy = k151_local_conversation_policy();
  const auto facts = local_conversation_scope_complete(policy) ? observe_boot(policy)
                                                              : K151ConversationBootFacts{};
#ifndef STACKCHAN_K151_HEAD_INIT_DIAGNOSTIC
  const auto boot = conversation_boot_stage(policy, facts);
#endif
  const auto approval = admit_conversation_boot(policy, facts);
#ifdef STACKCHAN_K151_HEAD_INIT_DIAGNOSTIC
  // The probe has no owner input loop, USB pairing, Wi-Fi or voice handoff.
  if (!approval || approval->mode != K151ConversationBuildMode::continuous ||
      !approval->reversible_owner_unlock) return;
  static K151OwnerCode credentials(K151DisplayStop::flag());
  static K151OwnerSession setup;
  armed = true;
  SetupEntropy entropy(true);
  (void)setup.start(approval->audio.exact_board_verified, approval->physical_lcd_verified,
                    nullptr, &credentials, {}, true);
  const bool cleanup = setup.shutdown();
  entropy.finish();
  armed = false;
  const auto evidence = setup.head_init_evidence(cleanup);
  K151HeadInitNvs::ImageIdentity image{};
  std::ranges::copy(esp_app_get_description()->app_elf_sha256, image.begin());
  K151HeadInitNvs recorder(K151DisplayStop::flag());
  const bool recorded = recorder.record(evidence, image);
  char line[96];
  const int size = std::snprintf(line, sizeof(line), "\n%s %u %u %u %u %u %u %u\n",
      "K151_HEAD_INIT_NVS_V2", unsigned(evidence.setup_stage), unsigned(evidence.outcome),
      unsigned(evidence.config.phase), unsigned(evidence.config.issue), unsigned(evidence.config.reg),
      unsigned(evidence.released), unsigned(recorded));
  if (size > 0 && size < int(sizeof(line))) report_terminal_usb(line, size);
  if (!cleanup) for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
#else
  auto setup_stage = K151OwnerSession::StartupStage::idle;
  bool released = true;
  if (approval) {
    static K151OwnerSession setup;
    armed = true;
    (void)setup.start(approval->audio.exact_board_verified, approval->physical_lcd_verified);
    setup_stage = setup.startup_stage();
    released = setup.shutdown();
    armed = false;
  }
  auto tx = ProbeTx::skipped;
  if (setup_stage == K151OwnerSession::StartupStage::ready && released) {
    // Allow Windows to reopen USB after reset. Send one frame, like DEVICE_HELLO.
    vTaskDelay(pdMS_TO_TICKS(3500));
    tx = k151_probe_scps_tx() ? ProbeTx::drained : ProbeTx::unconfirmed;
  }
  report_setup_startup(boot, setup_stage, released, tx);
  if (!released) for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
#endif
#else
#ifdef STACKCHAN_K151_PRIVATE_POLICY
  ESP_LOGI(kTag, "%s", k151_local_release_marker());
#else
  ESP_LOGW(kTag, "K151_CONVERSATION_REVIEW_NO_RELEASE");
  ESP_LOGI(kTag, "%s", K151OwnerCredentialCipher::compiled_link_marker());
#endif
  const auto& policy = k151_local_conversation_policy();
  if (!local_conversation_scope_complete(policy)) return;
  const auto facts = observe_boot(policy);
  const auto approval = admit_conversation_boot(policy, facts);
  if (!approval) {
    ESP_LOGE(kTag, "K151 operating boot evidence refused at %u",
             unsigned(conversation_boot_stage(policy, facts)));
    return;
  }
#ifdef STACKCHAN_K151_PRIVATE_POLICY
  if (const auto* marker = k151_local_policy_b_marker()) ESP_LOGI(kTag, "%s", marker);
#endif
  armed = true;
  const bool released = run_conversation(*approval, facts.factory_identity_sha256);
  armed = false;
  if (K151ConversationOwner::instance().installed_setup()) {
    unwatch_main_loop();
    report_end(released);
    // A software reset is also the only way out of an unverified cleanup.
    if (!K151DisplayStop::pressed()) restart_after_failure();
    if (released) wait_for_second_touch();
  }
  if (released) {
    const auto& owner = K151ConversationOwner::instance();
    const auto failure = owner.early_setup_failure();
    if (failure && !K151DisplayStop::flag().load()) {
      if (approval->mode == K151ConversationBuildMode::continuous &&
          approval->reversible_owner_unlock) {
        const auto packet = terminal_head_fault(*failure, owner.head_init_evidence(released));
        if (packet) return report_terminal_usb(packet->data(), packet->size());
      }
      report_early_setup_failure(*failure);
    }
  }
  if (!released) {
    ESP_LOGE(kTag, "K151 operating cleanup requires reset");
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
  }
#endif
}
