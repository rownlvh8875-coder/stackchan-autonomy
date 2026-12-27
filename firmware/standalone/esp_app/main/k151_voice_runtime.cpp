// SPDX-License-Identifier: MIT
#include "k151_voice_runtime.hpp"

#include "alarm_chime.hpp"
#include "end_trace.hpp"
#include "head_motion.hpp"
#include "k151_audio_hold_hooks.hpp"
#include "k151_camera.hpp"
#include "k151_lan_diag.hpp"
#include "k151_lan_voice.hpp"
#include "k151_mic_wake_memory.hpp"
#include "k151_question_pcm.hpp"
#include "k151_talk_over.hpp"
#include "turn_trace.hpp"
#include <ctime>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <utility>

namespace stackchan::standalone {
namespace {
constexpr int kMemoryWaitMs = 4000; // A write to a stalled link may take three seconds.
bool turn_psram_available(std::size_t free, std::size_t largest) {
  multi_heap_info_t heap{};
  heap_caps_get_info(&heap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return heap.total_free_bytes >= free && heap.largest_free_block >= largest &&
         heap.largest_free_block <= heap.total_free_bytes;
}
} // namespace

K151VoiceRuntime::K151VoiceRuntime(
    PersistentGuard& ledger, K151WifiTimePort& network,
    const std::atomic_bool& local_owner, const std::atomic_bool& paid_consent,
    const std::atomic_bool& budget_writes, const std::atomic_bool& stop,
    K151AudioBoardEvidence evidence, i2c_master_bus_handle_t board_bus,
    std::function<bool(K151VoiceStatus)> show_status)
    : ledger_(ledger), network_(network),
      owner_(local_owner), consent_(paid_consent), budget_writes_(budget_writes), stop_(stop),
      evidence_(evidence), board_bus_(board_bus),
      show_status_(std::move(show_status)),
      audio_([this] {
        auto hooks = k151_audio_hooks(codec_, owner_, stop_, consent_, evidence_, board_bus_);
        hooks.amp_on = [this, amp_on = std::move(hooks.amp_on)] {
          // The owner's loudness. Trials without the agent stay at the quiet setting.
          if (api_.agent().attached()) codec_.set_level(api_.agent().volume());
          TurnTrace::set(TurnTrace::Part::volume, static_cast<uint32_t>(codec_.volume()));
          return amp_on();
        };
        return hooks;
      }()),
      mic_(codec_), sink_(codec_, stop, paid_consent, local_owner),
      speaker_(audio_, sink_, stop, paid_consent, busy_,
               []() -> std::optional<uint64_t> {
                 const auto now_us = esp_timer_get_time();
                 if (now_us < 0) return std::nullopt;
                 return static_cast<uint64_t>(now_us / 1000);
               }),
      api_(network, paid_consent, local_owner, stop),
      dialog_(session_, ledger, api_.api(), speaker_, stop, paid_consent,
              network.admission_flag(), busy_),
      bridge_(mic_, stop, busy_),
      turn_(session_, ledger, dialog_, bridge_, audio_, stop, paid_consent, busy_,
            k151_allocate_question_pcm),
      wake_(session_, dialog_, mic_, audio_, model_),
      loop_(session_, ledger, wake_, turn_, audio_, model_, stop, paid_consent, busy_,
            [this] { return live_ready(); }) {}

K151VoiceRuntime::~K151VoiceRuntime() { stop(); }

bool K151VoiceRuntime::authorized() const {
  return owner_.load() && consent_.load() && budget_writes_.load() && !stop_.load();
}

bool K151VoiceRuntime::psram_ready() const {
  return live_ ? turn_psram_available(kLivePsramFree, kLiveLargestPsramBlock)
               : turn_psram_available(kRequiredPsramFree, kRequiredLargestPsramBlock);
}

bool K151VoiceRuntime::heap_ready() const {
  const auto enough = [this] {
    return k151_mic_wake_internal_heap_available() ||
           (live_ && live_->connected() && k151_live_internal_heap_available());
  };
  if (enough()) return true;
  if (!live_) return false;
  // On a weak link, sound that is still unsent fills the internal memory. Give up
  // the connection rather than the whole conversation loop.
  live_->rest();
  for (int waited = 0; waited < kMemoryWaitMs && !stop_.load(); waited += 20) {
    vTaskDelay(pdMS_TO_TICKS(20));
    if (enough()) return true;
  }
  return false;
}

bool K151VoiceRuntime::admission_ready() const {
  return authorized() && codec_.playback_available() && !audio_.stopped() &&
         ledger_.has_budget() && !ledger_.fatal() &&
         network_.live_network_ready() && heap_ready() && authorized();
}

bool K151VoiceRuntime::live_ready() const {
  // Check whole-turn capacity before opening the wake or question microphone.
  // After capture starts, allocations already consume some of that capacity.
  // Keep checking the internal heap floor at the actual turn boundaries.
  const bool before_capture = audio_.state() == AudioState::idle &&
      (session_.state() == State::wake_wait || session_.state() == State::ready ||
       session_.state() == State::cooldown);
  if (phase_ != Phase::operating || (before_capture && !psram_ready()) ||
      !admission_ready()) return false;
  switch (session_.state()) {
    case State::transcribe: return publish_status(K151VoiceStatus::transcribing);
    case State::think: return publish_status(K151VoiceStatus::generating);
    case State::synthesize: return publish_status(K151VoiceStatus::synthesizing);
    case State::play: return publish_status(K151VoiceStatus::playing);
    default: return true;
  }
}

bool K151VoiceRuntime::publish_status(K151VoiceStatus status) const {
  if (!authorized() || (show_status_ && !show_status_(status)) || !authorized()) return false;
#ifdef STACKCHAN_K151_LAN_DIAG
  lan::status(status);
#endif
  last_status_ = status;
  return true;
}

bool K151VoiceRuntime::enable_agent(AtomicKv& notes, bool follow_up) {
  if (phase_ != Phase::cold || !authorized()) return false;
  api_.enable_agent(notes);
  log_store_ = &notes;
  turn_.recover_cloud_failures(true);
  dialog_.tolerate_lost_link([this] { return !network_.live_network_ready(); });
  NativeVoiceLoop::Extras extras;
  if (follow_up) extras.follow_up_wanted = [this] { return api_.agent().conversation_open(); };
  extras.question_opened = [this](bool opened) {
    follow_up_open_ = opened;
    api_.agent().question_opened(opened);
    const auto now_us = esp_timer_get_time();
    if (live_ && now_us >= 0)
      live_->question_opened(static_cast<uint64_t>(now_us / 1000), static_cast<uint64_t>(std::time(nullptr)));
  };
  extras.alarm_due = [this](uint64_t now) { return api_.agent().timer_due(now); };
  extras.network_down = [this] { return !network_.live_network_ready(); };
  extras.play_alarm = [this](uint64_t now) {
    return publish_status(K151VoiceStatus::alarm) &&
           speaker_.play_pcm24k(alarm_chime(), now).complete;
  };
  extras.first_due = [this](uint64_t now, uint64_t unix_seconds) {
    if (!live_) return false;
    talk_first_.hear(model_.loud_ms(), now);
    const auto& agent = api_.agent();
    return talk_first_.due(agent.can_talk_first(unix_seconds), agent.last_talk_ms(), now, unix_seconds);
  };
  extras.speak_first = [this](uint64_t now, uint64_t unix_seconds) {
    talk_first_.tried(now, unix_seconds);
    return publish_status(K151VoiceStatus::playing) && live_->voice().speak_first(now, unix_seconds);
  };
  extras.talked_over = [this] {
    const bool over = live_ && live_->voice().interrupted() && codec_.talked_over();
    head::Quiet::hold = over;
    return over;
  };
  extras.went_on = [this](bool meant) {
    head::Quiet::hold = false;
    codec_.interruption_meant(meant);
  };
  return loop_.configure(std::move(extras));
}

bool K151VoiceRuntime::start(VoiceModelConfig models, std::span<const uint8_t> model_pack) {
  if (phase_ != Phase::cold || !K151CodecPort::playback_enabled_by_build() ||
      !evidence_.verified() || !K151CodecPort::is_registered_board_bus(board_bus_) ||
      model_pack.empty() || !models.valid() ||
      !ledger_.has_budget() || ledger_.fatal() || !network_.active() || !authorized())
    return false;
  models_ = std::move(models);
  model_pack_ = model_pack;
  phase_ = Phase::waiting_network;
  EndTrace::clear();
  return true;
}

bool K151VoiceRuntime::start_voice() {
  if (!k151_mic_wake_internal_heap_available() || !psram_ready() ||
      !network_.live_network_ready() || !audio_.initialize(authorized(), evidence_.verified()) ||
      !admission_ready()) return false;
  // Use the same checked read-only pack as the receive-only trial, so the
  // factory partition layout does not need a separate model partition.
  if (!model_.prepare_embedded(owner_, stop_, std::exchange(model_pack_, {}))) return false;
  const auto now_us = esp_timer_get_time();
  if (now_us < 0 || !start_live() || !psram_ready() || !model_.ready() || !admission_ready()) return false;
  session_.boot(static_cast<uint64_t>(now_us / 1000), true, model_.ready());
  session_.cloud_enable(true); // This local start already checked paid consent.
  phase_ = Phase::operating;
  return true;
}

bool K151VoiceRuntime::start_live() {
  if (!live_speech_model(models_.speech)) return true;
  if (!api_.agent().attached()) return false; // Bounded trials keep the reviewed three requests.
  live_ = std::make_unique<K151LiveConversation>(session_, ledger_, api_.agent(), speaker_, network_, owner_,
                                                 consent_, stop_, network_.admission_flag(),
                                                 [this] { (void)publish_status(K151VoiceStatus::playing); },
                                                 [this] { return look(); },
                                                 [this](float level) { codec_.expect_voice(level); },
                                                 [this] { return codec_.talked_over(); });
  if (!ledger_.use_live_limits() || !live_->start(models_.speech)) return false;
  if (log_store_) {
    live_log.load(*log_store_);
    live_log_ready = true;
#ifdef STACKCHAN_K151_LAN_DIAG
    lan::start(network_.admission_flag(), stop_);
#endif
  }
  turn_.use_live(&live_->voice());
  const bool listening = codec_.listen_while_speaking(k151_hear_talk_over);
#ifdef STACKCHAN_K151_DIRECT_LEAD
  if (listening && lead_.prepare(k151_allocate_question_pcm, [] {
        return static_cast<uint64_t>(esp_timer_get_time() / 1000);
      })) {
    codec_.attach(lead_);
    live_->voice().attach(lead_);
    OverTrace::lead_ready.store(true);
  }
#else
  (void)listening;
#endif
  return true;
}

std::vector<uint8_t> K151VoiceRuntime::look() {
  // The face says so before the camera opens.
  if (!publish_status(K151VoiceStatus::looking)) return {};
  auto jpeg = k151_take_picture(board_bus_, stop_);
  (void)publish_status(K151VoiceStatus::generating);
  return jpeg;
}

NativeVoiceStep K151VoiceRuntime::poll() {
  if (phase_ == Phase::cold || phase_ == Phase::stopped) return NativeVoiceStep::stopped;
  if (authorized() && network_.poll(stop_) && authorized()) {
    if (phase_ == Phase::waiting_network) {
      if (!network_.live_network_ready()) {
        if (network_.phase() != ConnectivityPhase::waiting_time ||
            publish_status(K151VoiceStatus::synchronizing_time)) return NativeVoiceStep::waiting_network;
        stop();
        return NativeVoiceStep::stopped;
      }
      if (!publish_status(K151VoiceStatus::starting_audio) || !start_voice()) {
        stop();
        return NativeVoiceStep::stopped;
      }
    }
    const auto now_us = esp_timer_get_time();
    const auto unix_time = std::time(nullptr);
    if (now_us >= 0 && unix_time >= 0) {
      const auto step = loop_.poll(static_cast<uint64_t>(now_us / 1000),
                                  static_cast<uint64_t>(unix_time), models_);
      // Nothing stays connected once the robot waits to be called again.
      if (live_) {
        if (step != NativeVoiceStep::answered && step != NativeVoiceStep::questioning &&
            step != NativeVoiceStep::cooldown) live_->voice().discard_lead();
        if (step == NativeVoiceStep::answered && !api_.agent().conversation_open())
          live_->voice().discard_lead();
        live_->voice().expire_lead();
        live_->record_result();
#ifdef STACKCHAN_K151_LAN_VOICE
        if (lan::voice::pending()) {
          if (step != NativeVoiceStep::listening || !wake_.active() || busy_.load() ||
              !live_->wireless_idle() || session_.state() != State::wake_wait) {
            lan::voice::reject();
          } else {
            if (!wake_.pause() || !publish_status(K151VoiceStatus::generating)) {
              stop();
              return NativeVoiceStep::stopped;
            }
            lan::voice::run(*live_, ledger_, [this] {
              return authorized() && !busy_.load() && audio_.state() == AudioState::idle &&
                     !audio_.stopped() && !ledger_.fatal() && network_.live_network_ready();
            }, {speaker_, [this]{ return codec_.talked_over(); },
                 [this]{ return publish_status(K151VoiceStatus::playing); }});
          }
        }
#endif
        if (step == NativeVoiceStep::listening || step == NativeVoiceStep::budget_wait ||
            step == NativeVoiceStep::waiting_network) {
          live_->rest();
          if (log_store_ && authorized()) live_log.flush(*log_store_);
        }
#ifdef STACKCHAN_K151_LAN_DIAG
        if (step == NativeVoiceStep::answered || step == NativeVoiceStep::turn_failed ||
            (step == NativeVoiceStep::listening && last_status_ != K151VoiceStatus::listening) ||
            (step == NativeVoiceStep::budget_wait && last_status_ != K151VoiceStatus::budget_wait))
          lan::snapshot();
#endif
      }
      if ((api_.model_check() || (live_ && live_->model_check())) && authorized()) {
        (void)loop_.cancel();
        return release_ports() && authorized() ? NativeVoiceStep::model_check
                                               : NativeVoiceStep::stopped;
      }
      bool shown = false;
      switch (step) {
        case NativeVoiceStep::listening: shown = publish_status(K151VoiceStatus::listening); break;
        case NativeVoiceStep::budget_wait: shown = publish_status(K151VoiceStatus::budget_wait); break;
        case NativeVoiceStep::questioning:
          shown = publish_status(session_.state() == State::record ? K151VoiceStatus::recording :
              follow_up_open_ ? K151VoiceStatus::follow_up :
              turn_.awaiting_quiet() ? K151VoiceStatus::awaiting_quiet : K151VoiceStatus::question);
          break;
        case NativeVoiceStep::turn_failed: shown = publish_status(K151VoiceStatus::turn_failed); break;
        case NativeVoiceStep::answered: shown = publish_status(K151VoiceStatus::returning); break;
        case NativeVoiceStep::alarm: shown = true; break;
        case NativeVoiceStep::cooldown:
          shown = publish_status(
              last_status_ == K151VoiceStatus::turn_failed ? K151VoiceStatus::turn_failed :
              last_status_ == K151VoiceStatus::question || last_status_ == K151VoiceStatus::awaiting_quiet ||
              last_status_ == K151VoiceStatus::no_question
                  ? K151VoiceStatus::no_question : K151VoiceStatus::returning);
          break;
        case NativeVoiceStep::trial_standby: return step;
        case NativeVoiceStep::waiting_network:
          shown = publish_status(network_.phase() == ConnectivityPhase::waiting_time
                                     ? K151VoiceStatus::synchronizing_time : K151VoiceStatus::connecting);
          break;
        default: break;
      }
      if (shown) return step;
    }
  }
  stop();
  return NativeVoiceStep::stopped;
}

void K151VoiceRuntime::stop(unsigned line) {
  if (phase_ == Phase::cold || phase_ == Phase::stopped) return;
  EndTrace::note(EndTrace::Part::runtime, line);
  if (audio_.state() != AudioState::cold) (void)loop_.cancel();
  (void)release_ports();
}

bool K151VoiceRuntime::finish_trial() {
  if (phase_ != Phase::operating || !authorized() || !loop_.finish_trial()) return false;
  return release_ports() && authorized();
}

bool K151VoiceRuntime::release_ports() {
  phase_ = Phase::stopped;
  OverTrace::lead_ready.store(false);
  if (live_) live_->voice().discard_lead();
#ifdef STACKCHAN_K151_LAN_DIAG
  lan::stop();
#endif
  if (live_) live_log_ready = false;
  model_pack_ = {};
  // A network step that never ends still uses this object. Leave it to the restart.
  if (live_ && !live_->shutdown()) (void)live_.release();
  turn_.use_live(nullptr);
  live_.reset();
  api_.end_agent_session(); // Conversation text never outlives the session.
  session_.cloud_enable(false);
  const bool codec_released = audio_.state() == AudioState::cold || codec_.shutdown();
  model_.close();
  return network_.shutdown() && codec_released && board_release_verified();
}

const char* K151VoiceRuntime::compiled_link_marker() {
  // Keep the call graph in the Xtensa ELF without starting any ports.
  auto volatile start = &K151VoiceRuntime::start;
  auto volatile poll = &K151VoiceRuntime::poll;
  (void)start;
  (void)poll;
  return "K151 native voice owner loop linked; NOT STARTED";
}
} // namespace stackchan::standalone
