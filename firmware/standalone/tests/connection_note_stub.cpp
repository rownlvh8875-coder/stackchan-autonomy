// SPDX-License-Identifier: MIT
// Host stand-in: name lookup, heap and radio readings exist only on the device.
#include "k151_connection_note.hpp"
#include <cassert>
#include <string_view>

struct esp_transport;
extern "C" void* esp_transport_get_error_handle(esp_transport*) { return nullptr; }

namespace stackchan::standalone {
void prepare_connection(const char* host) { assert(std::string_view(host) == "api.openai.com"); }
void note_connection_error(void*) {}
RadioQuiet::RadioQuiet(bool active) : active_(active) {}
RadioQuiet::~RadioQuiet() = default;
uint32_t elapsed_ms_since(int64_t) { return 0; }
} // namespace stackchan::standalone
