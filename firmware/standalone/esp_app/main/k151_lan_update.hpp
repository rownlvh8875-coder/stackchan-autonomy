// SPDX-License-Identifier: MIT
#pragma once
#ifdef STACKCHAN_K151_LAN_UPDATE
#include "lan_update.hpp"
#include <atomic>
#include <functional>

namespace stackchan::standalone::lan::update {
extern const uint8_t material[] asm("_binary_jarvis_update_start");
void boot();
bool authenticate(Request& request, std::span<const uint8_t> header, const uint8_t* challenge);
using Allowed = std::function<bool()>;
struct Pipe {
  uint8_t* block;
  std::function<size_t()> read;
  std::function<bool(size_t)> send;
};
bool run(const Request& request, const Pipe& io, const Allowed& allowed);
}
#endif
