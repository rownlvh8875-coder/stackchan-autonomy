// SPDX-License-Identifier: MIT
// One 32-byte PBKDF2-HMAC-SHA256 block (RFC 8018) over an exposed SHA-256
// compression engine. The keyed pads are hashed once, so each iteration costs
// two compressions instead of a complete MAC operation with allocations.
#pragma once

#include "saved_owner_credentials.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace stackchan::standalone {

struct alignas(4) Sha256Block { std::array<uint8_t, 64> bytes{}; };
struct alignas(4) Sha256State { std::array<uint8_t, 32> bytes{}; }; // Big-endian words

// Engine: begin(), end(), start(block, state) from the SHA-256 initial value,
// and resume(state, block) from a saved state. keep_going runs between batches
// with the engine released, so STOP and other crypto users are not blocked.
template <class Engine, class KeepGoing>
bool pbkdf2_hmac_sha256(Engine& sha, std::span<const uint8_t> password,
                        std::span<const uint8_t> salt, uint64_t iterations,
                        KeepGoing keep_going, std::span<uint8_t, 32> output) {
  constexpr uint64_t kBatch = 1024;
  constexpr size_t kMaxSalt = 256;
  std::ranges::fill(output, uint8_t{0});
  if (password.empty() || password.size() > 64 || salt.empty() || salt.size() > kMaxSalt ||
      iterations == 0 || !keep_going()) return false;
  Sha256Block pad, message;
  Sha256State inner, outer, digest;
  struct Wipe {
    Sha256Block& a; Sha256Block& b; Sha256State& c; Sha256State& d; Sha256State& e;
    ~Wipe() {
      for (auto* block : {&a, &b}) wipe_secret(block->bytes.data(), block->bytes.size());
      for (auto* state : {&c, &d, &e}) wipe_secret(state->bytes.data(), state->bytes.size());
    }
  } wipe{pad, message, inner, outer, digest};
  const auto put_length = [](Sha256Block& block, size_t hashed_bytes) {
    const uint64_t bits = uint64_t(hashed_bytes) * 8;
    for (size_t i = 0; i < 8; ++i) block.bytes[56 + i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
  };
  // Second half of every HMAC: a 32-byte digest after one 64-byte pad.
  const auto load_digest = [&] {
    std::ranges::copy(digest.bytes, message.bytes.begin());
  };

  sha.begin();
  for (const auto& [value, state] : {std::pair{uint8_t{0x36}, &inner}, std::pair{uint8_t{0x5c}, &outer}}) {
    pad.bytes.fill(value);
    for (size_t i = 0; i < password.size(); ++i) pad.bytes[i] ^= password[i];
    sha.start(pad, *state);
  }
  // U1 = HMAC(password, salt || INT32BE(1)), with standard SHA-256 padding.
  digest = inner;
  const size_t text = salt.size() + 4, blocks = (text + 9 + 63) / 64;
  for (size_t b = 0; b < blocks; ++b) {
    message.bytes.fill(0);
    for (size_t i = 0; i < 64; ++i) {
      const size_t at = b * 64 + i;
      if (at < salt.size()) message.bytes[i] = salt[at];
      else if (at == text - 1) message.bytes[i] = 1;
      else if (at == text) message.bytes[i] = 0x80;
    }
    if (b + 1 == blocks) put_length(message, 64 + text);
    sha.resume(digest, message);
  }
  message.bytes.fill(0);
  message.bytes[32] = 0x80;
  put_length(message, 64 + 32);
  load_digest();
  digest = outer;
  sha.resume(digest, message);
  std::ranges::copy(digest.bytes, output.begin());

  for (uint64_t i = 1; i < iterations; ++i) {
    if (i % kBatch == 0) {
      sha.end();
      if (!keep_going()) {
        wipe_secret(output.data(), output.size());
        return false;
      }
      sha.begin();
    }
    load_digest();
    digest = inner;
    sha.resume(digest, message);
    load_digest();
    digest = outer;
    sha.resume(digest, message);
    for (size_t n = 0; n < output.size(); ++n) output[n] ^= digest.bytes[n];
  }
  sha.end();
  if (keep_going()) return true;
  wipe_secret(output.data(), output.size());
  return false;
}

// Published test vector. Proves the engine's byte order and resume on this chip
// before a key it derives may seal or open the owner's settings.
template <class Engine>
bool pbkdf2_sha256_self_test(Engine& sha) {
  constexpr std::array<uint8_t, 8> password{'p', 'a', 's', 's', 'w', 'o', 'r', 'd'};
  constexpr std::array<uint8_t, 4> salt{'s', 'a', 'l', 't'};
  constexpr std::array<uint8_t, 32> expected{
      0xae, 0x4d, 0x0c, 0x95, 0xaf, 0x6b, 0x46, 0xd3, 0x2d, 0x0a, 0xdf, 0xf9, 0x28, 0xf0, 0x6d, 0xd0,
      0x2a, 0x30, 0x3f, 0x8e, 0xf3, 0xc2, 0x51, 0xdf, 0xd6, 0xe2, 0xd8, 0x5a, 0x95, 0x47, 0x4c, 0x43};
  std::array<uint8_t, 32> output{};
  return pbkdf2_hmac_sha256(sha, password, salt, 2, [] { return true; }, std::span(output)) &&
         output == expected;
}

} // namespace stackchan::standalone
