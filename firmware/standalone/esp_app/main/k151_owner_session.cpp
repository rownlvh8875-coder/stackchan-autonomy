// SPDX-License-Identifier: MIT
#include "k151_owner_session.hpp"

#include "k151_board_bus.hpp"
#include "k151_board_setup.hpp"
#include "k151_display_stop.hpp"
#include "k151_install_hold.hpp"
#include <esp_timer.h>
#include <sdkconfig.h>
#include <algorithm>
#include <array>
#include <utility>

namespace stackchan::standalone {
namespace {
constexpr uint64_t kPollIntervalMs = 50;
constexpr uint64_t kVoiceReviewTimeoutMs = 30'000;
constexpr uint64_t kUnlockInputTimeoutMs = 120'000;
constexpr uint64_t kUnlockDeriveTimeoutMs = 60'000;
constexpr uint64_t kUnlockFailureDisplayMs = 30'000;
constexpr SetupStartupLcd recorded_head_lcd(TouchConsentPhase phase) {
  switch (phase) {
    case TouchConsentPhase::clear_for_arm: return SetupStartupLcd::keep_head_clear;
    case TouchConsentPhase::wait_arm_press: return SetupStartupLcd::ready_for_touch;
    case TouchConsentPhase::arm_press: return SetupStartupLcd::touch_seen_holding;
    case TouchConsentPhase::arm_release: return SetupStartupLcd::hold_accepted_lift;
    default: return SetupStartupLcd::not_shown;
  }
}
#if defined(CONFIG_ESP_CONSOLE_UART_DEFAULT) && !defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED)
constexpr bool kSeparateUartConsole = true;
#else
constexpr bool kSeparateUartConsole = false;
#endif
}

K151OwnerSession::K151OwnerSession() : stop_(K151DisplayStop::flag()) {}
K151OwnerSession::~K151OwnerSession() { (void)shutdown(); }

bool K151OwnerSession::on_owner_task() const {
  return task_ && task_ == xTaskGetCurrentTaskHandle() && core_ == xPortGetCoreID();
}

bool K151OwnerSession::start(bool exact_board_verified, bool physical_lcd_verified,
                             SavedOwnerCredentials* saved, OwnerUnlockPort* unlock,
                             SetupStartupObserver observe_startup, bool continuous_setup,
                             DeviceProvisionPort* provision) {
  if (task_) return false;
  startup_stage_ = StartupStage::preconditions;
  if ((saved && unlock) || (continuous_setup && !unlock) || (provision && !continuous_setup) || stop_.load() || !exact_board_verified || !physical_lcd_verified ||
      !kSeparateUartConsole || !K151InstallHold::device_activation_allowed() ||
      lv_is_initialized()) return false;
  startup_stage_ = StartupStage::owner_task;
  task_ = xTaskGetCurrentTaskHandle();
  if (!task_) return false;
  core_ = xPortGetCoreID();
  continuous_setup_ = continuous_setup;
  observe_startup_ = std::move(observe_startup);
  record_startup();
  using Failure = scpswire::SetupFailure;
  const auto abort = [this](std::optional<Failure> diagnosis = std::nullopt) {
    (void)abort_setup(diagnosis);
    return false;
  };

  startup_stage_ = StartupStage::board_bus;
  if (!k151::open_board_bus(bus_) || stop_.load() || !restore_board_setup(bus_) || stop_.load())
    return abort();
  startup_stage_ = StartupStage::lvgl;
  lv_init();
  owns_lvgl_ = lv_is_initialized();
  if (!owns_lvgl_) return abort();
  startup_stage_ = StartupStage::panel;
  if (!panel_.start(bus_, true)) return abort();
  startup_stage_ = StartupStage::view;
  if (!view_.attach(panel_, physical_lcd_verified, true, true)) return abort();
  if (provision) {
    // The owner installed these settings and the paid-voice choice over USB.
    // No head sensor, pairing, lock code or review touch is used on this path.
    const auto now_us = esp_timer_get_time();
    if (now_us < 0) return abort(Failure::clock_invalid);
    const auto now = static_cast<uint64_t>(now_us / 1000);
    owner_.store(true);
    setup_input_.store(true);
    const auto loaded = setup_.restore_provisioned(*provision, settings_, now);
    if (stop_.load()) return abort();
    if (loaded != ProvisionLoad::absent) {
      last_sample_ms_ = unlock_started_ms_ = now;
      startup_stage_ = StartupStage::ready;
      if (loaded == ProvisionLoad::loaded && settings_.paid_voice) {
        if (!view_.present_installed_setup()) return abort();
        provisioned_ = restored_setup_ = direct_unlock_ = true;
        step_ = Step::ready;
        return true;
      }
      owner_.store(false);
      setup_input_.store(false);
      setup_.stop();
      if (!view_.present_unlock_failure(K151SetupLvgl::UnlockFailure::installed_settings))
        return abort();
      step_ = Step::unlock_failed;
      return true;
    }
    owner_.store(false);
    setup_input_.store(false);
  }
  if (continuous_setup_) {
    const auto present = unlock->inspect();
    if (present == ReadCode::failure || stop_.load()) return abort(Failure::owner_storage);
    if (present == ReadCode::found) {
      if (!view_.present_unlock(K151SetupLvgl::UnlockScreen::enter)) return abort();
      const auto now_us = esp_timer_get_time();
      if (now_us < 0 || stop_.load()) return abort(Failure::clock_invalid);
      last_sample_ms_ = unlock_started_ms_ = static_cast<uint64_t>(now_us / 1000);
      unlock_ = unlock;
      saved_ = &unlock_->credentials();
      direct_unlock_ = true;
      startup_stage_ = StartupStage::ready;
      step_ = Step::unlock_input;
      return true;
    }
    touch_.enable_setup_retouch();
    usb_.enable_hello_resends();
  }
  startup_stage_ = StartupStage::presence_frame;
  if (!view_.begin_head_setup(saved || unlock)) return abort(Failure::head_presence_display);
  startup_evidence_.last_lcd = SetupStartupLcd::checking_head_sensor;
  record_startup();
  startup_stage_ = StartupStage::head;
  if (!touch_.attach_for_setup(bus_, exact_board_verified, true)) {
    switch (touch_.setup_init_stage()) {
      case K151HeadTouchOwner::SetupInitStage::bus: return abort(Failure::head_init_bus);
      case K151HeadTouchOwner::SetupInitStage::configuration: return abort(Failure::head_init_config);
      default: return abort(Failure::head_init_clock);
    }
  }
  startup_stage_ = StartupStage::clock;
  const auto now_us = esp_timer_get_time();
  if (now_us < 0 || stop_.load()) return abort(Failure::head_init_clock);
  last_sample_ms_ = static_cast<uint64_t>(now_us / 1000);
  board_verified_ = exact_board_verified;
  lcd_verified_ = physical_lcd_verified;
  unlock_ = unlock;
  saved_ = unlock ? &unlock->credentials() : saved;
  startup_stage_ = StartupStage::ready;
  step_ = Step::head_touch;
  return true;
}

HeadInitEvidence K151OwnerSession::head_init_evidence(bool released) const {
  auto outcome = HeadInitOutcome::not_reached;
  const auto detail = touch_.setup_config_detail();
  if (detail.is_failure()) outcome = HeadInitOutcome::config_failed;
  else if (startup_stage_ == StartupStage::ready)
    outcome = direct_unlock_ ? HeadInitOutcome::saved_setup : HeadInitOutcome::ready;
  else if (touch_.setup_init_stage() == K151HeadTouchOwner::SetupInitStage::bus)
    outcome = HeadInitOutcome::bus_failed;
  else if (startup_stage_ == StartupStage::head || startup_stage_ == StartupStage::clock)
    outcome = HeadInitOutcome::clock_failed;
  return {static_cast<uint8_t>(startup_stage_), outcome, detail, released,
          touch_.setup_control_reads()};
}

bool K151OwnerSession::request_voice_review(bool paid_scope_approved, bool budget_scope_approved,
                                              bool allow_first_budget, bool one_paid_turn,
                                              std::optional<RebootTrialBoot> reboot_trial) {
  if (speech_model_name(selected_speech_model()).empty() || usb_.running() ||
      (saved_ && one_paid_turn) ||
      (reboot_trial && (one_paid_turn || reboot_trial != reboot_trial_boot())) ||
      !paid_scope_approved || !budget_scope_approved || stop_.load())
    return false;
  const auto now_us = esp_timer_get_time();
  if (now_us < 0 || static_cast<uint64_t>(now_us / 1000) < last_sample_ms_) {
    (void)abort_setup();
    return false;
  }
  const auto now = static_cast<uint64_t>(now_us / 1000);
  const bool first_budget_allowed = allow_first_budget && (provisioned_ || !restored_setup_);
  if (continuous_setup_ && direct_unlock_ && restored_setup_ && !one_paid_turn && !reboot_trial) {
    if (!view_.approve_unlocked_voice()) {
      (void)abort_setup();
      return false;
    }
    allow_first_budget_ = first_budget_allowed; // Creates a missing budget only.
    paid_consent_.store(true);
    budget_writes_.store(true);
    step_ = Step::voice_ready;
    return true;
  }
  if (!view_.begin_voice_review(now, first_budget_allowed, true, one_paid_turn, reboot_trial)) {
    (void)abort_setup();
    return false;
  }
  voice_review_started_ms_ = last_sample_ms_ = now;
  allow_first_budget_ = first_budget_allowed;
  one_paid_turn_ = one_paid_turn;
  step_ = Step::voice_review;
  return true;
}

std::optional<RebootTrialBoot> K151OwnerSession::reboot_trial_boot() const {
  if (!on_owner_task() || step_ != Step::ready || !saved_ || stop_.load()) return std::nullopt;
  return restored_setup_ ? RebootTrialBoot::after_reboot : RebootTrialBoot::before_reboot;
}

SpeechModel K151OwnerSession::selected_speech_model() const {
  if (!on_owner_task() || step_ != Step::ready || !setup_.ready() || stop_.load())
    return SpeechModel::none;
  return setup_.secrets_.speech_model();
}

bool K151OwnerSession::enter_model_check() {
  if (!on_owner_task() || stop_.load() || usb_.running() ||
      (step_ != Step::ready && (!handoff_taken_ || step_ != Step::voice_ready))) return false;
  paid_consent_.store(false);
  budget_writes_.store(false);
  setup_input_.store(false);
  if (unlock_) unlock_->cancel();
  setup_.stop();
  if (!view_.present_model_check()) return false;
  step_ = Step::model_check;
  return !stop_.load();
}

K151OwnerSession::Step K151OwnerSession::poll() {
  using Failure = scpswire::SetupFailure;
  if (!task_) return Step::idle;
  if (!on_owner_task()) return Step::fault;
  if (step_ == Step::stopped || step_ == Step::fault) return step_;
  // The borrower must stop voice and its monitor before releasing the bus.
  if (handoff_taken_) {
    if (!stop_.load()) return step_;
    paid_consent_.store(false);
    budget_writes_.store(false);
    return Step::stopped;
  }
  if (stop_.load()) return abort_setup();
  // Do not poll head touch or USB after handoff. Voice owns further access to
  // the display STOP input, and setup timeouts no longer govern the session.
  if (step_ == Step::ready || step_ == Step::voice_ready || step_ == Step::model_check) return step_;
  const auto now_us = esp_timer_get_time();
  if (now_us < 0) return abort_setup(Failure::clock_invalid);
  const auto now = static_cast<uint64_t>(now_us / 1000);
  if (now < last_sample_ms_) return abort_setup(Failure::clock_backwards);
  if (step_ == Step::unlock_failed) {
    return now - unlock_started_ms_ >= kUnlockFailureDisplayMs ? abort_setup() : step_;
  }
  if (now - last_sample_ms_ > HeadTouchConsent::kMaxSampleGapMs)
    return abort_setup(Failure::sample_gap);
  if (now - last_sample_ms_ < kPollIntervalMs) return step_;
  last_sample_ms_ = now;

  if (step_ == Step::voice_review) {
    if (!setup_.ready()) return abort_setup();
    if (now - voice_review_started_ms_ >= kVoiceReviewTimeoutMs)
      return fail_unlock(K151SetupLvgl::UnlockFailure::voice_approval_timeout, now);
    const auto review = view_.poll_voice_review(now, true);
    if (review == K151SetupLvgl::ReviewResult::fault || stop_.load()) return abort_setup();
    if (review == K151SetupLvgl::ReviewResult::approved) {
      paid_consent_.store(true);
      budget_writes_.store(true);
      step_ = Step::voice_ready;
    }
    return step_;
  }

  if (direct_unlock_ && (step_ == Step::unlock_input || step_ == Step::unlock_deriving))
    return poll_unlock(now);
  const auto event = touch_.poll_once(now);
  if (stop_.load()) return abort_setup();
  if (event == TouchConsentEvent::invalidated)
    return abort_setup(touch_.last_read_failed() ? Failure::sensor_read : Failure::head_input);
  if (step_ == Step::unlock_input || step_ == Step::unlock_deriving) return poll_unlock(now);
  if (step_ == Step::head_touch && event == TouchConsentEvent::none) {
    const auto phase = touch_.phase();
    if (phase != head_setup_phase_) {
      if (!view_.present_head_setup_phase(phase)) return abort_setup(Failure::head_presence_display);
      head_setup_phase_ = phase;
      startup_evidence_.last_lcd = recorded_head_lcd(phase);
      record_startup();
    }
    return step_;
  }
  if (step_ == Step::head_touch && event == TouchConsentEvent::owner_window_open) {
    if (unlock_) {
      const auto present = unlock_->inspect();
      if (present == ReadCode::failure || stop_.load()) return abort_setup(Failure::owner_storage);
      if (present == ReadCode::found) {
        if (!view_.present_unlock(K151SetupLvgl::UnlockScreen::enter)) return abort_setup();
        unlock_started_ms_ = now;
        return step_ = Step::unlock_input;
      }
    } else if (saved_) {
      setup_input_.store(true);
      const auto restored = setup_.restore_saved(*saved_, now);
      if (restored == SavedSetupLoad::unusable) return abort_setup(Failure::owner_storage);
      if (restored == SavedSetupLoad::restored) {
        if (!view_.present_saved_setup())
          return abort_setup();
        restored_setup_ = true;
        return step_ = Step::ready;
      }
      setup_input_.store(false);
    }
    // Admission was verified before start. The USB port independently checks
    // the current head window, shared latches, LCD and unclaimed driver.
    startup_evidence_.hello_queue = SetupHelloQueue::uncertain;
    record_startup();
    auto usb_now = now;
    if (observe_startup_) {
      const auto after_record_us = esp_timer_get_time();
      if (after_record_us < 0) return abort_setup(Failure::clock_invalid);
      usb_now = static_cast<uint64_t>(after_record_us / 1000);
      if (usb_now < now) return abort_setup(Failure::clock_backwards);
      if (usb_now - now > HeadTouchConsent::kMaxSampleGapMs) return abort_setup(Failure::sample_gap);
    }
    const auto failure = usb_.start(usb_now, board_verified_, lcd_verified_, kSeparateUartConsole, true);
    startup_evidence_.hello_queue = failure ? SetupHelloQueue::rejected : SetupHelloQueue::queued;
    record_startup();
    if (failure) return abort_setup(*failure);
    setup_input_.store(true);
    if (!view_.present(TouchConsentPhase::owner_window, OwnerSetupPhase::hold, true, false, true))
      return abort_setup(Failure::pairing_display);
    startup_evidence_.last_lcd = SetupStartupLcd::hello_queued;
    record_startup();
    observe_startup_ = {};
    step_ = Step::pairing;
  } else if (step_ == Step::pairing) {
    if (!usb_.poll_once(now, true)) return abort_setup();
    if (event == TouchConsentEvent::final_confirmed) {
      if (!usb_.finalize_after_touch(now) || !setup_.ready() ||
          !view_.present(TouchConsentPhase::consumed, setup_.phase(), true, false, true) ||
          !usb_.close_completed_transport() || !setup_.ready()) return abort_setup();
      if (unlock_ && !speech_model_name(setup_.secrets_.speech_model()).empty()) {
        std::array<char, kOwnerCodeLength> generated{};
        const OwnerCode code(generated);
        const bool ok = unlock_->generate(generated) &&
            view_.present_unlock(K151SetupLvgl::UnlockScreen::enroll, &code);
        wipe_secret(reinterpret_cast<unsigned char*>(generated.data()), generated.size());
        if (!ok) return abort_setup();
        unlock_enrolling_ = true;
        unlock_started_ms_ = now;
        return step_ = Step::unlock_input;
      }
      step_ = Step::ready;
    }
  }
  return step_;
}

K151OwnerSession::Step K151OwnerSession::poll_unlock(uint64_t now) {
  using Choice = K151SetupLvgl::UnlockChoice;
  const bool deriving = step_ == Step::unlock_deriving;
  using Failure = K151SetupLvgl::UnlockFailure;
  if (!direct_unlock_ && !owner_.load()) return abort_setup();
  if (now - unlock_started_ms_ >= (deriving ? kUnlockDeriveTimeoutMs : kUnlockInputTimeoutMs))
    return fail_unlock(deriving ? Failure::key_timeout : Failure::input_timeout, now);
  const auto choice = view_.poll_unlock();
  if (choice == Choice::cancel) {
    if (continuous_setup_ && unlock_enrolling_) return fail_unlock(Failure::canceled, now);
    return step_ = shutdown() ? Step::stopped : Step::fault;
  }
  if (choice == Choice::fault || stop_.load()) return abort_setup();
  if (!deriving) {
    if (choice != Choice::confirm) return step_;
    using Screen = K151SetupLvgl::UnlockScreen;
    if (continuous_setup_ && unlock_enrolling_) {
      // Show and acknowledge the release before launching expensive key work.
      // Keep the code outside the view while rendering removes its labels.
      std::array<char, kOwnerCodeLength> code{};
      std::ranges::copy(view_.unlock_input_.code(), code.begin());
      const bool started = view_.present_unlock(Screen::enroll_deriving) &&
                           unlock_->begin(OwnerCode(code));
      wipe_secret(reinterpret_cast<unsigned char*>(code.data()), code.size());
      if (!started) return fail_unlock(Failure::key_preparation, now);
    } else if (!unlock_->begin(view_.unlock_input_.code()) || !view_.present_unlock(Screen::deriving)) {
      return abort_setup();
    }
    unlock_started_ms_ = now;
    return step_ = Step::unlock_deriving;
  }
  const auto state = unlock_->state();
  if (state == OwnerUnlockPort::State::deriving) return step_;
  if (state != OwnerUnlockPort::State::ready) return fail_unlock(Failure::key_preparation, now);
  if (!unlock_enrolling_) {
    if (direct_unlock_) owner_.store(true);
    setup_input_.store(true);
    if (setup_.restore_saved(*saved_, now) != SavedSetupLoad::restored) return abort_setup();
    restored_setup_ = true;
  }
  if (!setup_.ready() || !view_.finish_unlock(restored_setup_)) return abort_setup();
  return step_ = Step::ready;
}

K151OwnerSession::Step K151OwnerSession::fail_unlock(
    K151SetupLvgl::UnlockFailure failure, uint64_t now) {
  if (!continuous_setup_ || !unlock_enrolling_ || stop_.load()) return abort_setup();
  owner_.store(false);
  setup_input_.store(false);
  unlock_->cancel();
  unlock_ = nullptr;
  saved_ = nullptr;
  setup_.stop();
  if (!view_.present_unlock_failure(failure)) return abort_setup();
  unlock_started_ms_ = now;
  return step_ = Step::unlock_failed;
}

std::optional<K151VoiceHandoff> K151OwnerSession::handoff() {
  if (!on_owner_task() || handoff_taken_ || step_ != Step::voice_ready || !setup_.ready() ||
      !paid_consent_.load() || !budget_writes_.load() || stop_.load())
    return std::nullopt;
  handoff_taken_ = true;
  return K151VoiceHandoff{setup_, panel_, view_, bus_, paid_consent_, budget_writes_,
                         allow_first_budget_, one_paid_turn_,
                         restored_setup_ ? nullptr : saved_, installed_settings()};
}

bool K151OwnerSession::shutdown() {
  if (!task_) return true;
  if (!on_owner_task()) return false;
  observe_startup_ = {};
  step_ = Step::stopped;
  paid_consent_.store(false);
  budget_writes_.store(false);
  setup_input_.store(false);
  if (unlock_) unlock_->cancel();
  unlock_ = nullptr;
  saved_ = nullptr;
  setup_.stop();
  if (!usb_.shutdown()) return false;
  const bool head_released = touch_.detach();
  const bool panel_released = !owns_lvgl_ || (view_.detach(true) && panel_.shutdown());
  if (panel_released && owns_lvgl_) {
    lv_deinit();
    owns_lvgl_ = false;
  }
  if (!head_released || !panel_released) return false;
  // IDF can report pin-deinit failure after releasing the bus wrapper.
  // Discard the ambiguous pointer and keep the cleanup failure latched.
  if (bus_ && i2c_del_master_bus(std::exchange(bus_, nullptr)) != ESP_OK)
    bus_release_unverified_ = true;
  return !bus_release_unverified_;
}

void K151OwnerSession::record_startup() {
  if (observe_startup_ && !stop_.load()) observe_startup_(startup_evidence_);
}

K151OwnerSession::Step K151OwnerSession::abort_setup(
    std::optional<scpswire::SetupFailure> diagnosis) {
  const bool early = step_ == Step::head_touch || (step_ == Step::idle && diagnosis);
  const bool released = shutdown();
  const bool stopped = stop_.load();
  if (early && !stopped) early_setup_failure_ = diagnosis;
  step_ = stopped && released ? Step::stopped : Step::fault;
  return step_;
}

const char* K151OwnerSession::compiled_link_marker() {
  auto volatile start = &K151OwnerSession::start;
  auto volatile poll = &K151OwnerSession::poll;
  auto volatile review = &K151OwnerSession::request_voice_review;
  auto volatile handoff = &K151OwnerSession::handoff;
  (void)start;
  (void)poll;
  (void)review;
  (void)handoff;
  return "K151 local setup owner task linked; NOT STARTED";
}

}  // namespace stackchan::standalone
