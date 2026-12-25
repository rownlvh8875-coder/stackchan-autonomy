// SPDX-License-Identifier: MIT
// Draft, read-only native-model placement contract; never installs a partition.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
namespace stackchan::standalone {
inline constexpr uint32_t kNativeModelPartitionOffset = 0x00f00000;
inline constexpr size_t kNativeModelPartitionBytes = 1048576;
// Exact 291168-byte pinned ESP-SR pack followed by 0xff to the partition end.
inline constexpr char kNativeModelPartitionSha256[] =
    "db6897b22519e7bb3a3bd020400f5dc5c39e74e8af2860bbd9f0263460122c28";
bool verify_k151_model_assets(const std::atomic_bool& local_owner,
                             const std::atomic_bool& physical_stop);
} // namespace stackchan::standalone
