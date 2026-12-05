// SPDX-License-Identifier: MIT
#pragma once

#include <string_view>

namespace stackchan::standalone {

struct K151FunctionalStopEvidence {
  std::string_view audible_front_stop{};
  std::string_view v3_front_stop{};
  std::string_view modified_usb_stop{};
  std::string_view december_01_stop{};
  std::string_view owner_approval_sha256{};
};

struct K151StopEvidenceVerdict {
  bool functional_evidence_accepted_by_owner = false;
  bool electrical_safety_proven = false;
};

inline constexpr K151StopEvidenceVerdict assess_k151_functional_stop(
    const K151FunctionalStopEvidence& evidence) {
  // The full commit IDs pin the sanitized live reports. The Dec 1 report
  // records the fc1d2fb diagnostic image. These observations establish
  // interrupted PCM submissions, amplifier standby and TX idle, plus the
  // owner's audible STOP confirmation for the V3 front-panel trial.
  // The approval digest binds the owner, date, hobby scope, report commits
  // and residual electrical risks in the reviewed 2026-12-05 record.
  return {
      .functional_evidence_accepted_by_owner =
          evidence.audible_front_stop == "0db277b837d5a987a4b7c7fc6d28218e30677f05" &&
          evidence.v3_front_stop == "e88b2170b2e9e4e43b45fdb43d592527ca7a8528" &&
          evidence.modified_usb_stop == "3466b6afdf3d1d550fb77900020c5835307ef0ee" &&
          evidence.december_01_stop == "989771a38e05d08fe46af2e2446080e05628bd0f" &&
          evidence.owner_approval_sha256 ==
              "20fefd324ea718d08806f85154db5938e3f38c949caf93abbbb513b49cae3d7f",
      .electrical_safety_proven = false,
  };
}

} // namespace stackchan::standalone
