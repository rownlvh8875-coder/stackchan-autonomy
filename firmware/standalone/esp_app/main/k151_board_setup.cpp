// SPDX-License-Identifier: MIT
#include "k151_board_setup.hpp"

#include "board_evidence.hpp"
#include "k151_board_bus.hpp"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace stackchan::standalone {
namespace {
constexpr int kTimeoutMs = 30;
BoardSetupBefore seen_before{};
} // namespace

const BoardSetupBefore& board_setup_before() { return seen_before; }

bool restore_board_setup(i2c_master_bus_handle_t bus) {
  if (!k151::is_registered_board_bus(bus)) return false;
  std::array<i2c_master_dev_handle_t, 2> chips{};
  const auto add = [&](k151::Device id, i2c_master_dev_handle_t& chip) {
    i2c_device_config_t config{};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = k151::kProbeAddresses[k151::index(id)];
    config.scl_speed_hz = 100'000;
    return i2c_master_bus_add_device(bus, &config, &chip) == ESP_OK;
  };
  const auto read = [&](BoardChip chip, uint8_t reg, uint8_t& value) {
    return i2c_master_transmit_receive(chips[size_t(chip)], &reg, 1, &value, 1, kTimeoutMs) == ESP_OK;
  };
  const auto write = [&](BoardChip chip, uint8_t reg, uint8_t value) {
    const uint8_t command[]{reg, value};
    return i2c_master_transmit(chips[size_t(chip)], command, sizeof(command), kTimeoutMs) == ESP_OK;
  };
  uint8_t pmic{}, expander{};
  const bool ready =
      add(k151::Device::pmic_axp2101, chips[0]) && add(k151::Device::io_aw9523, chips[1]) &&
      read(BoardChip::pmic, 0x03, pmic) && pmic == 0x4a &&
      read(BoardChip::expander, 0x10, expander) && expander == 0x23 &&
      apply_board_settings(read, write, [](unsigned ms) { vTaskDelay(pdMS_TO_TICKS(ms) + 1); },
                           seen_before);
  bool released = true;
  for (const auto chip : chips)
    if (chip && i2c_master_bus_rm_device(chip) != ESP_OK) released = false;
  return ready && released;
}
} // namespace stackchan::standalone
