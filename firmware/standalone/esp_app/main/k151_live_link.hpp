// SPDX-License-Identifier: MIT
// Fixed-host TLS WebSocket for the speech-to-speech service, and the free
// weather look-up that the model may ask for. Network task only.
#pragma once

#include "k151_wifi_time.hpp"
#include "live_talk.hpp"

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace stackchan::standalone {

class K151LiveLink final : public LiveLink {
 public:
  K151LiveLink(const K151WifiTimePort& network, const std::atomic_bool& consent,
               const std::atomic_bool& owner, const std::atomic_bool& stop);
  ~K151LiveLink() override;
  bool open() override;
  bool send(std::string_view text) override;
  Read read(std::vector<uint8_t>& message, unsigned wait_ms) override;
  void close() override;
  void expire_ticket(); // Network task only, also while idle.
  // Coordinates of a town only. Empty for every other call.
  std::optional<std::string> look_up(const LiveCall& call) const;
  // The service refused the key or the model.
  bool model_check() const { return model_check_.load(); }

 private:
  struct Socket;
  bool allowed() const;
  const K151WifiTimePort& network_;
  const std::atomic_bool& consent_;
  const std::atomic_bool& owner_;
  const std::atomic_bool& stop_;
  std::unique_ptr<Socket> socket_;
  std::unique_ptr<Socket> saved_;
  std::atomic_bool model_check_{false};
};

} // namespace stackchan::standalone
