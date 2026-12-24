// SPDX-License-Identifier: MIT
// Compare the engine-based derivation with Python's hashlib (argv vectors).
#include "pbkdf2_sha256.hpp"
#undef NDEBUG
#include <cassert>
#include <iostream>
#include <string>
#include <vector>
using namespace stackchan::standalone;

struct SoftSha {
  bool held = false, corrupt = false;
  unsigned holds = 0;
  void begin() { assert(!held); held = true; ++holds; }
  void end() { assert(held); held = false; }
  void start(const Sha256Block& b, Sha256State& s) {
    constexpr std::array<uint32_t, 8> iv{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                         0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    for (size_t i = 0; i < 32; ++i) s.bytes[i] = uint8_t(iv[i / 4] >> (24 - 8 * (i % 4)));
    resume(s, b);
  }
  void resume(Sha256State& s, const Sha256Block& b) {
    assert(held);
    static constexpr std::array<uint32_t, 64> k{
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
    const auto be = [](const uint8_t* p) {
      return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; };
    const auto r = [](uint32_t x, int n) { return x >> n | x << (32 - n); };
    uint32_t w[64], v[8], h[8];
    for (int i = 0; i < 16; ++i) w[i] = be(&b.bytes[4 * i]);
    for (int i = 16; i < 64; ++i)
      w[i] = w[i-16] + (r(w[i-15],7) ^ r(w[i-15],18) ^ w[i-15] >> 3) + w[i-7] +
             (r(w[i-2],17) ^ r(w[i-2],19) ^ w[i-2] >> 10);
    for (int i = 0; i < 8; ++i) v[i] = h[i] = be(&s.bytes[4 * i]);
    for (int i = 0; i < 64; ++i) {
      const uint32_t a = v[7] + (r(v[4],6) ^ r(v[4],11) ^ r(v[4],25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
      const uint32_t c = (r(v[0],2) ^ r(v[0],13) ^ r(v[0],22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
      for (int n = 7; n > 0; --n) v[n] = v[n-1];
      v[4] += a; v[0] = a + c;
    }
    for (int i = 0; i < 32; ++i) s.bytes[i] = uint8_t((h[i/4] + v[i/4]) >> (24 - 8 * (i % 4)));
    if (corrupt) s.bytes[5] ^= 1;
  }
};

int main(int argc, char** argv) {
  assert(argc % 3 == 1);
  const auto bytes = [](const char* s) {
    const std::string t(s); return std::vector<uint8_t>(t.begin(), t.end()); };
  for (int i = 1; i < argc; i += 3) {
    SoftSha sha;
    std::array<uint8_t, 32> out{};
    assert(pbkdf2_hmac_sha256(sha, bytes(argv[i]), bytes(argv[i + 1]), std::stoull(argv[i + 2]),
                              [&] { return !sha.held; }, std::span(out)));
    for (auto b : out) { char hex[3]; std::snprintf(hex, 3, "%02x", b); std::cout << hex; }
    std::cout << "\n";
  }
  SoftSha good, bad;
  bad.corrupt = true;
  assert(pbkdf2_sha256_self_test(good) && !pbkdf2_sha256_self_test(bad) && !good.held && !bad.held);
  // STOP between batches: no partial key, and the engine is released.
  SoftSha stopped;
  std::array<uint8_t, 32> out{};
  unsigned checks = 0;
  assert(!pbkdf2_hmac_sha256(stopped, bytes("p"), bytes("s"), 600'000, [&] { return ++checks < 4; }, std::span(out)));
  assert(checks == 4 && !stopped.held && out == (std::array<uint8_t, 32>{}));
  const std::vector<uint8_t> long_password(65), none;
  const auto yes = [] { return true; };
  assert(!pbkdf2_hmac_sha256(stopped, long_password, bytes("s"), 1, yes, std::span(out)));
  assert(!pbkdf2_hmac_sha256(stopped, none, bytes("s"), 1, yes, std::span(out)));
  assert(!pbkdf2_hmac_sha256(stopped, bytes("p"), bytes("s"), 0, yes, std::span(out)));
}
