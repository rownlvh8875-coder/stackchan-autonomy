// SPDX-License-Identifier: MIT
// Reads owner settings from the last sector of the running OTA1 slot.
#pragma once

#include "device_provision.hpp"

namespace stackchan::standalone {

class K151DeviceProvision final : public DeviceProvisionPort {
 public:
  explicit K151DeviceProvision(std::span<const uint8_t, 32> board) {
    std::ranges::copy(board, board_.begin());
  }
  ProvisionLoad load(RuntimeSecrets& secrets, DeviceSettings& settings) override;

 private:
  std::array<uint8_t, 32> board_{};
};

} // namespace stackchan::standalone
