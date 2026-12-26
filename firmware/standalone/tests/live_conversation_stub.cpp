// SPDX-License-Identifier: MIT
// The runtime tests use the three-step path. Any speech-to-speech call is an error.
#include "k151_live_conversation.hpp"

#include <cstdlib>

namespace stackchan::standalone {
struct K151LiveLink::Socket {};
K151LiveLink::K151LiveLink(const K151WifiTimePort& network, const std::atomic_bool& consent,
                           const std::atomic_bool& owner, const std::atomic_bool& stop)
    : network_(network), consent_(consent), owner_(owner), stop_(stop) { std::abort(); }
K151LiveLink::~K151LiveLink() = default;
bool K151LiveLink::allowed() const {
  return owner_.load() && consent_.load() && !stop_.load() && network_.live_network_ready();
}
bool K151LiveLink::open() { return false; }
bool K151LiveLink::send(std::string_view) { return false; }
LiveLink::Read K151LiveLink::read(std::vector<uint8_t>&, unsigned) { return Read::lost; }
void K151LiveLink::close() {}
bool K151LiveTask::stop() { return true; }
K151LiveConversation::K151LiveConversation(
    Session& session, PersistentGuard& ledger, GptAgent& agent, VoiceSpeakerPort& speaker,
    const K151WifiTimePort& network, const std::atomic_bool& owner, const std::atomic_bool& consent,
    const std::atomic_bool& stop, const std::atomic_bool& trusted_time, std::function<void()>,
    std::function<std::vector<uint8_t>()>, std::function<void(float)>, std::function<bool()>)
    : agent_(agent), link_(network, consent, owner, stop), talk_(link_, decoder_),
      voice_(session, ledger, talk_, agent, speaker, stop, consent, trusted_time, {}) {}
K151LiveConversation::~K151LiveConversation() = default;
bool K151LiveConversation::start(std::string) { return false; }
void K151LiveConversation::question_opened(uint64_t, uint64_t) {}
bool K151LiveConversation::shutdown() { return true; }
} // namespace stackchan::standalone
