// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <optional>

namespace stackchan::standalone {

enum class HeadInitConfigPhase : uint8_t {
  none, initial_mode, pad_snapshot, pad_write, immediate_readback, settled_mode, settled_readback
};
enum class HeadInitConfigIssue : uint8_t { none, io, mismatch };

struct HeadInitConfigDetail {
  HeadInitConfigPhase phase{};
  HeadInitConfigIssue issue{};
  uint8_t reg{};
  bool operator==(const HeadInitConfigDetail&) const = default;

  constexpr bool is_failure() const {
    using Phase = HeadInitConfigPhase;
    using Issue = HeadInitConfigIssue;
    if (issue != Issue::io && issue != Issue::mismatch) return false;
    switch (phase) {
      case Phase::initial_mode:
      case Phase::settled_mode:
        return reg == 0x08 || reg == 0x09;
      case Phase::pad_snapshot:
      case Phase::pad_write:
        if (issue != Issue::io) return false;
        [[fallthrough]];
      case Phase::immediate_readback:
      case Phase::settled_readback:
        return reg == 0x02 || reg == 0x03 || reg == 0x0a || reg == 0x0c || reg == 0x0e;
      case Phase::none: return false;
    }
    return false;
  }
};

enum class HeadInitOutcome : uint8_t {
  not_reached, ready, config_failed, bus_failed, clock_failed, saved_setup
};

struct HeadInitControlReads {
  std::optional<uint8_t> initial_0x09{};
  std::optional<uint8_t> settled_0x09{};
};

struct HeadInitEvidence {
  uint8_t setup_stage; // K151OwnerSession::StartupStage
  HeadInitOutcome outcome;
  HeadInitConfigDetail config{};
  bool released{};
  HeadInitControlReads control_reads{};

  constexpr bool valid() const {
    if (outcome == HeadInitOutcome::config_failed)
      return setup_stage == 8 && config.is_failure();
    if (config != HeadInitConfigDetail{}) return false;
    switch (outcome) {
      case HeadInitOutcome::not_reached: return setup_stage < 8;
      case HeadInitOutcome::ready:
      case HeadInitOutcome::saved_setup: return setup_stage == 10;
      case HeadInitOutcome::bus_failed: return setup_stage == 8;
      case HeadInitOutcome::clock_failed: return setup_stage == 8 || setup_stage == 9;
      case HeadInitOutcome::config_failed: return false;
    }
    return false;
  }
};

}  // namespace stackchan::standalone
