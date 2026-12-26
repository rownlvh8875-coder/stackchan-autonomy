// SPDX-License-Identifier: MIT
#include "k151_https_voice.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <utility>
#include <esp_http_client.h>

using namespace stackchan::standalone;

struct esp_http_client {
  esp_http_client_config_t config{};
};

namespace {
constexpr std::string_view kReply = R"({"output_text":"mock"})";
enum class Phase { header, body };
enum class Outcome { success, stop, deadline, error };

esp_http_client client;
Phase phase;
Outcome outcome;
std::atomic_bool stopped{false};
int64_t elapsed_ms;
int permits, opens, writes, headers, reads, closes, cleanups;
size_t delivered;
int lost_connections = 0, full_queues = 0, blocked_writes = 0;
int stuck_connections = 0;  // These take part of the body and then nothing more.
bool open_connection = false;
bool fail_after_tls = false, took_part = false;

int pause_read(int calls) {
  if (outcome == Outcome::error) return ESP_FAIL;
  if (outcome == Outcome::deadline || calls == 1) {
    elapsed_ms += 1500;
    if (outcome == Outcome::stop) stopped = true;
    return -ESP_ERR_HTTP_EAGAIN;
  }
  return ESP_OK;
}
}

extern "C" int64_t esp_timer_get_time() { return (1000 + elapsed_ms) * 1000; }
extern "C" esp_err_t esp_crt_bundle_attach(void*) { return ESP_OK; }

extern "C" esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t* config) {
  assert(config->method == HTTP_METHOD_POST && config->timeout_ms == 6000);
  assert(config->crt_bundle_attach == esp_crt_bundle_attach && config->disable_auto_redirect);
  assert(std::string_view(config->host) == "api.openai.com");
  assert(std::string_view(config->path) == "/v1/responses");
  client.config = *config;
  return &client;
}
extern "C" esp_err_t esp_http_client_set_header(esp_http_client_handle_t, const char*, const char*) {
  return ESP_OK;
}
extern "C" esp_err_t esp_http_client_open(esp_http_client_handle_t h, int size) {
  assert(h == &client && permits == 1 && size > 0 && writes == 0 && !open_connection);
  assert(h->config.timeout_ms == 6000);
  ++opens;
  esp_http_client_event_t event{HTTP_EVENT_ERROR, h->config.user_data, nullptr, nullptr};
  if (opens <= lost_connections) {
    assert(h->config.event_handler(&event) == ESP_OK);
    return ESP_FAIL;
  }
  event.event_id = HTTP_EVENT_ON_CONNECTED;
  assert(h->config.event_handler(&event) == ESP_OK);
  open_connection = !fail_after_tls;
  return fail_after_tls ? ESP_FAIL : ESP_OK;
}
extern "C" esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t h, int timeout) {
  // Reads and writes only on an open connection; connecting has more time.
  assert(h == &client && writes == 0 && timeout == (open_connection ? 1500 : 6000));
  h->config.timeout_ms = timeout;
  return ESP_OK;
}
extern "C" int esp_http_client_write(esp_http_client_handle_t h, const char* data, int size) {
  assert(h == &client && size > 0 && open_connection && !writes);
  if (opens <= stuck_connections) {
    if (!std::exchange(took_part, true)) return size / 2;
    elapsed_ms += 1500;
    return 0;
  }
  if (blocked_writes < full_queues) {
    ++blocked_writes;
    elapsed_ms += 1500;
    return 0;
  }
  assert(!writes++);
  assert(std::string_view(data, size).find("synthetic question") != std::string_view::npos);
  return size;
}
extern "C" int64_t esp_http_client_fetch_headers(esp_http_client_handle_t h) {
  assert(h == &client && writes == 1 && !stopped && elapsed_ms < 30000);
  assert(h->config.timeout_ms == 1500); // STOP is checked at least this often.
  if (++headers == 1) {
    esp_http_client_event_t event{HTTP_EVENT_ON_HEADER, h->config.user_data, "content-type",
                                  "application/json"};
    assert(h->config.event_handler(&event) == ESP_OK);
  }
  if (phase == Phase::header) {
    const auto result = pause_read(headers);
    if (result != ESP_OK) return result;
  }
  return kReply.size();
}
int response_status = 200;
extern "C" int esp_http_client_get_status_code(esp_http_client_handle_t) { return response_status; }
extern "C" esp_http_client_transport_t esp_http_client_get_transport_type(esp_http_client_handle_t) {
  return HTTP_TRANSPORT_OVER_SSL;
}
extern "C" bool esp_http_client_is_chunked_response(esp_http_client_handle_t) { return false; }
extern "C" int esp_http_client_read(esp_http_client_handle_t h, char* data, int size) {
  assert(h == &client && !stopped && elapsed_ms < 30000);
  ++reads;
  if (phase == Phase::body) {
    if (outcome == Outcome::success) {
      if (reads == 2) return pause_read(1);
    } else {
      const auto result = pause_read(reads);
      if (result != ESP_OK) return result;
    }
  }
  const auto remaining = kReply.size() - delivered;
  if (!remaining) return 0;
  const auto count = phase == Phase::body && reads == 1 ? kReply.size() / 2 : remaining;
  assert(size >= static_cast<int>(count));
  std::memcpy(data, kReply.data() + delivered, count);
  delivered += count;
  return count;
}
extern "C" bool esp_http_client_is_complete_data_received(esp_http_client_handle_t) {
  return delivered == kReply.size();
}
extern "C" esp_err_t esp_http_client_close(esp_http_client_handle_t h) {
  assert(h == &client);
  open_connection = took_part = false;
  ++closes;
  return ESP_OK;
}
extern "C" esp_err_t esp_http_client_cleanup(esp_http_client_handle_t h) {
  assert(h == &client && closes >= 1 && !open_connection && !cleanups++);
  return ESP_OK;
}

int main() {
  const std::atomic_bool owner{true};
  const K151HttpsVoicePort::Request request{httpwire::Endpoint::responses, "model", {},
                                            "synthetic question", {}};
  const K151HttpsVoicePort port;
  for (const auto test_phase : {Phase::header, Phase::body}) {
    phase = test_phase;
    for (const auto test_outcome : {Outcome::success, Outcome::stop, Outcome::deadline, Outcome::error}) {
      outcome = test_outcome;
      stopped = false;
      elapsed_ms = 0;
      permits = opens = writes = headers = reads = closes = cleanups = 0;
      delivered = 0;
      K151HttpsVoicePort::Reply reply;
      const bool ok = port.post_once(request, "mock-token", [] { return true; }, owner, stopped,
                                     [] { return ++permits == 1; }, reply);
      assert(ok == (outcome == Outcome::success));
      assert(permits == 1 && opens == 1 && writes == 1 && closes == 1 && cleanups == 1);
      const auto phase_calls = phase == Phase::header ? headers : reads;
      if (ok) {
        assert(std::string(reply.body.begin(), reply.body.end()) == kReply);
        assert(reply.received_ms == 2500);
        assert(phase_calls == (phase == Phase::header ? 2 : 4));
      } else {
        assert(reply.body.empty() && reply.received_ms == 0);
        assert(phase_calls == (outcome == Outcome::deadline ? 20 : 1));
      }
    }
  }
  phase = Phase::body;
  for (const int status : {401, 403, 404}) {
    response_status = status;
    stopped = false;
    elapsed_ms = 0;
    permits = opens = writes = headers = reads = closes = cleanups = 0;
    delivered = 0;
    K151HttpsVoicePort::Reply reply;
    assert(!port.post_once(request, "mock-token", [] { return true; }, owner, stopped,
                           [] { return ++permits == 1; }, reply));
    assert(reply.status == status && reply.body.empty() && reply.received_ms == 0);
    assert(permits == 1 && opens == 1 && writes == 1 && headers == 1 && reads == 0 &&
           closes == 1 && cleanups == 1);
  }
  // A weak link: a request may start over until its last byte is handed over.
  response_status = 200;
  for (const auto [lost, full, after_tls, stuck, expected] :
       {std::array{2, 3, 0, 0, 1}, std::array{3, 0, 0, 0, 0}, std::array{0, 0, 1, 0, 0},
        std::array{0, 30, 0, 0, 0}, std::array{0, 0, 0, 2, 1}, std::array{0, 0, 0, 3, 0}}) {
    stuck_connections = stuck;
    phase = Phase::header;
    outcome = Outcome::success;
    lost_connections = lost;
    full_queues = full;
    fail_after_tls = after_tls != 0;
    stopped = false;
    blocked_writes = 0;
    elapsed_ms = 0;
    permits = opens = writes = headers = reads = closes = cleanups = 0;
    delivered = 0;
    K151HttpsVoicePort::Reply reply;
    const bool ok = port.post_once(request, "mock-token", [] { return true; }, owner, stopped,
                                   [] { return ++permits == 1; }, reply);
    assert(ok == (expected == 1) && permits == 1 && cleanups == 1 && !open_connection);
    assert(opens == (expected ? std::max(lost, stuck) + 1 : 3) && writes == expected);
    assert(closes == opens && elapsed_ms < 30000);
  }
}
