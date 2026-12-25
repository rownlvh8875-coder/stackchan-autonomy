// SPDX-License-Identifier: MIT
#include "k151_wakenet_port.hpp"
#include <esp_memory_utils.h>
#include <psa/crypto.h>
#include <array>

namespace stackchan::standalone {
bool K151WakeNetPort::prepare_embedded(const std::atomic_bool& owner,
    const std::atomic_bool& stop,std::span<const uint8_t> pack) {
  const auto allowed=[&] {return owner.load() && !stop.load();};
  if(local_assets_attempted_ || attempted_ || !allowed())return false;
  local_assets_attempted_=true;
  // srmodel_load has no length parameter. Never parse unverified/mutable data.
  if(pack.size()!=291168 || !pack.data() || !esp_ptr_in_drom(pack.data()) ||
     !esp_ptr_in_drom(pack.data()+pack.size()-1) || esp_ptr_external_ram(pack.data()) ||
     esp_ptr_external_ram(pack.data()+pack.size()-1))return false;
  constexpr std::array<uint8_t,32> expected{
    0x36,0xbc,0x82,0x59,0xb7,0x03,0xf4,0xad,0xf8,0x3b,0x38,0xbf,0x63,0x7c,0x7e,0x4f,
    0x1d,0x79,0x42,0x34,0x47,0xb9,0x66,0x35,0x35,0x14,0xca,0x95,0xd9,0x26,0x9f,0x9e};
  std::array<uint8_t,32> digest{};
  size_t produced=0;
  // Pinned IDF6.1 uses Mbed TLS4.1 / PSA Crypto, not legacy sha256.h.
  // No keys or persistent-storage operations. Do not free shared PSA globals.
  if(psa_crypto_init()!=PSA_SUCCESS || !allowed() ||
     psa_hash_compute(PSA_ALG_SHA_256,pack.data(),pack.size(),digest.data(),
                      digest.size(),&produced)!=PSA_SUCCESS ||
     produced!=digest.size() || digest!=expected || !allowed())return false;
  if(!prepare_verified(allowed(),true,&owner,&stop,pack.data()))return false;
  if(!allowed()) {close();return false;}
  return ready();
}
} // namespace stackchan::standalone
