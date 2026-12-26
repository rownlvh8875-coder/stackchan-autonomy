// SPDX-License-Identifier: MIT
#pragma once

#include "head_init_evidence.hpp"
#include "scps_usb_wire.hpp"

namespace stackchan::standalone {

// Only for the terminal USB writer after continuous setup has released the
// hardware. The first 13 bytes remain a complete SCPS failure. No new pairing
// opcode, setup retry, register access or persistent diagnostic storage.
inline std::optional<std::vector<uint8_t>> terminal_head_fault(
    scpswire::SetupFailure failure, const HeadInitEvidence& head) {
  using Failure = scpswire::SetupFailure;
  if (!head.released || !head.valid() ||
      !((failure == Failure::head_input && head.outcome == HeadInitOutcome::ready) ||
        (failure == Failure::head_init_config && head.outcome == HeadInitOutcome::config_failed)))
    return std::nullopt;
  auto frame = scpswire::encode(scpswire::Op::local_setup_fault,
                                std::array{static_cast<uint8_t>(failure)});
  if (!frame) return std::nullopt;
  const auto& reads = head.control_reads;
  const uint8_t flags = (reads.initial_0x09 ? 1 : 0) | (reads.settled_0x09 ? 2 : 0);
  frame->insert(frame->end(), {'K', 'H', 'T', '1', head.setup_stage,
      static_cast<uint8_t>(head.outcome), static_cast<uint8_t>(head.config.phase),
      static_cast<uint8_t>(head.config.issue), head.config.reg, 1, flags,
      reads.initial_0x09.value_or(0), reads.settled_0x09.value_or(0)});
  put32(*frame, crc32(*frame));
  return frame;
}

}  // namespace stackchan::standalone
