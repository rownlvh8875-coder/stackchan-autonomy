// SPDX-License-Identifier: MIT
// Compile-only K151 SCPS-exclusive USB Serial/JTAG transport.
// Never instantiated or started by HOLD app_main.
#pragma once

#include "scps_usb_wire.hpp"
#include "k151_head_touch_owner.hpp"
#include "k151_owner_setup.hpp"
#include "k151_secure_pc_setup.hpp"
#include "k151_setup_lvgl.hpp"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace stackchan::standalone {

#ifdef STACKCHAN_K151_CONVERSATION_SETUP_PROBE
bool k151_probe_scps_tx();
#endif

class K151ScpsUsbPort final {
 public:
  static const char* compiled_link_marker();
  // Must be constructed, polled and destroyed on ONE owning FreeRTOS task/core.
  K151ScpsUsbPort(K151HeadTouchOwner& touch, K151LocalOwnerSetup& setup,
                  K151SetupLvgl& display, const std::atomic_bool& physical_stop)
      : touch_(touch), setup_(setup), display_(display),
        stop_(physical_stop), pairing_(physical_stop) {}
  K151ScpsUsbPort(const K151ScpsUsbPort&)=delete;
  K151ScpsUsbPort& operator=(const K151ScpsUsbPort&)=delete;
  ~K151ScpsUsbPort();

  // Trust must be established OFF-USB. The already verified display and
  // sensor must be owned exclusively; SCFG must not own USB Serial/JTAG.
  // Returns a fixed failure code, or no failure once DEVICE_HELLO is queued.
  std::optional<scpswire::SetupFailure> start(
      uint64_t now_ms, bool exact_board_verified, bool trusted_lcd_verified,
      bool uart_console_verified, bool usb_exclusively_owned);
  // The owner task must hold the verified LVGL display mutex before a
  // PC hello is processed. False means no display update and a hard fault.
  bool poll_once(uint64_t now_ms,bool lvgl_lock_held);

  // Only the owner task calls this after polling Si12T and consuming a real
  // 3-second head-touch gesture. Sole path to RAM-only credential commit.
  bool finalize_after_touch(uint64_t now_ms);
  // Deliver the terminal reply and give up USB before the voice handoff.
  bool close_completed_transport();

  bool shutdown();   // Returns resource release status, even after a protocol fault.
  bool running() const { return running_ && !faulted_; }
  bool completed() const { return state_==State::complete; }
  bool faulted() const { return faulted_; }
  void enable_hello_resends() { if (!attempted_) resend_hello_ = true; }

 private:
  enum class State : uint8_t {
    cold, wait_pc_hello, wait_sealed, pending_local_review,
    waiting_touch, complete, stopped, fault
  };
  bool process(const scpswire::Frame& f,uint64_t now_ms,
               bool lvgl_lock_held);
  bool send(scpswire::Op kind,std::span<const uint8_t> payload={});
  bool fault();
  void scrub_pending();
  K151HeadTouchOwner& touch_;
  K151LocalOwnerSetup& setup_;
  K151SetupLvgl& display_;
  const std::atomic_bool& stop_;
  K151SecurePcSetup pairing_;
  scpswire::Reader frames_;
  std::vector<uint8_t> pending_; // SEALED bytes only, never plaintext.
  std::optional<std::array<uint8_t, K151SecurePcSetup::kHelloBytes>> retained_hello_;
  uint64_t last_hello_ms_ = 0;
  uint64_t began_ms_=0;
  State state_=State::cold;
  bool trusted_lcd_=false;
  bool attempted_=false;
  bool running_=false;
  bool faulted_=false;
  bool resend_hello_ = false;
};

} // namespace stackchan::standalone
