// SPDX-License-Identifier: MIT
#include "k151_head_motion.hpp"

#include "k151_board_bus.hpp"
#include "k151_face_screen.hpp"
#include "turn_trace.hpp"

#include <driver/uart.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs.h>

namespace stackchan::standalone {
namespace {
// As wired in the factory firmware: servos on UART1, their supply switched by
// pin 0 of the PY32 expander on the board bus.
constexpr auto kLine = UART_NUM_1;
constexpr int kTxPin = 6, kRxPin = 7, kBaud = 1'000'000;
constexpr uint16_t kSwitchAddress = 0x6f;
constexpr uint8_t kVersion = 0x02, kDirection = 0x03, kOutput = 0x05, kPullUp = 0x09, kPullDown = 0x0b;
constexpr uint8_t kSupplyPin = 0x01;
constexpr int kI2cTimeoutMs = 30;
constexpr uint32_t kServoStartMs = 400;
constexpr int kFactoryYawZero = 460, kFactoryPitchZero = 620;

uint32_t now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

// The straight-ahead position that the factory setup stored. Read only.
int factory_zero(const char* key, int fallback) {
  nvs_handle_t handle{};
  if (nvs_open("servo", NVS_READONLY, &handle) != ESP_OK) return fallback;
  int32_t value = -1;
  const bool found = nvs_get_i32(handle, key, &value) == ESP_OK;
  nvs_close(handle);
  // A head this far off its factory position would point outside the safe range.
  return found && value >= fallback - 150 && value <= fallback + 150 ? static_cast<int>(value) : fallback;
}
} // namespace

bool K151HeadMotion::set_supply(bool on) {
  const auto change = [&](uint8_t reg, bool bit) {
    uint8_t value{};
    if (i2c_master_transmit_receive(switch_, &reg, 1, &value, 1, kI2cTimeoutMs) != ESP_OK) return false;
    const uint8_t command[]{reg, static_cast<uint8_t>(bit ? value | kSupplyPin : value & ~kSupplyPin)};
    return i2c_master_transmit(switch_, command, sizeof(command), kI2cTimeoutMs) == ESP_OK;
  };
  if (!on) return change(kOutput, false);
  return change(kPullDown, false) && change(kPullUp, true) && change(kDirection, true) && change(kOutput, true);
}

bool K151HeadMotion::start(i2c_master_bus_handle_t bus) {
  if (switch_ || line_open_ || stop_.load() || !k151::is_registered_board_bus(bus)) return false;
  i2c_device_config_t device{};
  device.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  device.device_address = kSwitchAddress;
  device.scl_speed_hz = 100'000;
  uint8_t version{};
  const bool found = i2c_master_bus_add_device(bus, &device, &switch_) == ESP_OK &&
      i2c_master_transmit_receive(switch_, &kVersion, 1, &version, 1, kI2cTimeoutMs) == ESP_OK &&
      version != 0 && version != 0xff;
  uart_config_t line{};
  line.baud_rate = kBaud;
  line.data_bits = UART_DATA_8_BITS;
  line.parity = UART_PARITY_DISABLE;
  line.stop_bits = UART_STOP_BITS_1;
  line.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
  line.source_clk = UART_SCLK_DEFAULT;
  if (found && uart_driver_install(kLine, 256, 0, 0, nullptr, 0) == ESP_OK) {
    line_open_ = true;
    if (uart_param_config(kLine, &line) == ESP_OK &&
        uart_set_pin(kLine, kTxPin, kRxPin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) == ESP_OK &&
        set_supply(true)) {
      supply_on_ms_ = mood_since_ms_ = now_ms();
      driver_.emplace(static_cast<head::ServoPort&>(*this), factory_zero("zero_pos_1", kFactoryYawZero),
                      factory_zero("zero_pos_2", kFactoryPitchZero));
      if (task_.start(task_step, this, head::Follower::kStepMs, "head")) return true;
    }
  }
  (void)stop();
  return false;
}

bool K151HeadMotion::stop() {
  if (!task_.stop()) return false;
  head::Quiet::turning = false;
  if (line_open_) {
    if (driver_) driver_->relax();
    (void)uart_wait_tx_done(kLine, pdMS_TO_TICKS(10));
    if (uart_driver_delete(kLine) == ESP_OK) line_open_ = false;
  }
  driver_.reset();
  if (switch_) {
    const bool off = set_supply(false);
    if (i2c_master_bus_rm_device(switch_) != ESP_OK) return false;
    switch_ = nullptr;
    if (!off) return false;
  }
  return !line_open_;
}

bool K151HeadMotion::send(std::span<const uint8_t> bytes) {
  return uart_write_bytes(kLine, bytes.data(), bytes.size()) == static_cast<int>(bytes.size());
}

std::size_t K151HeadMotion::request(std::span<const uint8_t> bytes, std::span<uint8_t> reply) {
  // Let the short acknowledgements of earlier commands pass first.
  (void)uart_wait_tx_done(kLine, pdMS_TO_TICKS(5));
  vTaskDelay(pdMS_TO_TICKS(2));
  (void)uart_flush_input(kLine);
  if (!send(bytes)) return 0;
  (void)uart_wait_tx_done(kLine, pdMS_TO_TICKS(5));
  const int size = uart_read_bytes(kLine, reply.data(), servo::kFeedbackBytes + 6, pdMS_TO_TICKS(6));
  return size > 0 ? static_cast<std::size_t>(size) : 0;
}

bool K151HeadMotion::step() {
  if (stop_.load()) {
    driver_->relax();
    return false;
  }
  const auto now = now_ms();
  if (now - supply_on_ms_ < kServoStartMs) return true;
  const auto wanted = wanted_.load();
  const auto mood = K151FaceScreen::mood(static_cast<K151VoiceStatus>(wanted & 0xffU));
  if (mood != mood_) {
    mood_ = mood;
    mood_since_ms_ = now;
  }
  const bool hold = head::Quiet::hold.load() && (mood == face::Mood::listening || mood == face::Mood::calm);
  const auto pose = hold ? driver_->target()
                         : head::wanted(mood, static_cast<RobotFace>(wanted >> 8U), now, now - mood_since_ms_);
  driver_->tick(pose, head::pace(mood));
  head::Quiet::turning = driver_->turning();
  using Part = TurnTrace::Part;
  TurnTrace::set(Part::head_state, static_cast<uint32_t>(driver_->state()));
  if (mood != face::Mood::thinking && mood != face::Mood::speaking) return !driver_->failed();
  TurnTrace::set(Part::head_yaw, static_cast<uint32_t>(driver_->seen()[0]));
  TurnTrace::set(Part::head_pitch, static_cast<uint32_t>(driver_->seen()[1]));
  TurnTrace::set(Part::head_load, static_cast<uint32_t>(driver_->highest_load()));
  TurnTrace::set(Part::head_volts, static_cast<uint32_t>(driver_->lowest_voltage()));
  return !driver_->failed();
}

bool K151HeadMotion::task_step(void* self) { return static_cast<K151HeadMotion*>(self)->step(); }

} // namespace stackchan::standalone
