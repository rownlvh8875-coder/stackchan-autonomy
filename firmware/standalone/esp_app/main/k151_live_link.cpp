// SPDX-License-Identifier: MIT
#include "k151_live_link.hpp"

#include "audio_wipe.hpp"
#include "k151_connection_note.hpp"
#include "over_trace.hpp"
#include "turn_trace.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_timer.h>
#include <esp_transport_ssl.h>
#include <esp_transport_ws.h>
#ifdef ESP_PLATFORM
#include <lwip/sockets.h>
#endif
#include <utility>

namespace stackchan::standalone {
namespace {
constexpr char kHost[] = "generativelanguage.googleapis.com";
constexpr char kPath[] = "/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent";
constexpr int kConnectAttempts = 3;
constexpr int kConnectTimeoutMs = 6000; // Long enough for one lost first packet.
constexpr int kReadTimeoutMs = 3000;    // Inside a message that has begun.
constexpr int kWriteTimeoutMs = 3000;
constexpr std::size_t kMaxMessageBytes = 192 * 1024;

bool ascii_key(std::string_view key) {
  return key.size() >= 16 && key.size() <= 220 &&
         std::ranges::all_of(key, [](unsigned char c) { return c > 0x20 && c < 0x7f; });
}
} // namespace

struct K151LiveLink::Socket {
  // Reuse only the closed, fixed-host TLS transport. Every WebSocket, API
  // header, decoder and conversation starts fresh, including after resumption.
  explicit Socket(std::unique_ptr<Socket> previous)
      : tls(previous ? std::exchange(previous->tls, nullptr) : esp_transport_ssl_init()),
        expires(previous ? previous->expires : 0) {}
  esp_transport_handle_t tls;
  int64_t expires;
  esp_transport_handle_t ws = tls ? esp_transport_ws_init(tls) : nullptr;
  std::array<uint8_t, 1024> chunk{};
  std::string outgoing;
  std::size_t frame_left = 0;
  bool continuation = false;
  int64_t handed_over = 0; // When the latest message was passed on, or 0.
  void disconnect() {
    wipe_audio_bytes(chunk);
    if (ws) {
      (void)esp_transport_close(ws);
      (void)esp_transport_destroy(ws);
      ws = nullptr;
    }
    std::string{}.swap(outgoing);
  }
  ~Socket() {
    disconnect();
    if (tls) (void)esp_transport_destroy(tls);
  }
};

K151LiveLink::K151LiveLink(const K151WifiTimePort& network, const std::atomic_bool& consent,
                           const std::atomic_bool& owner, const std::atomic_bool& stop)
    : network_(network), consent_(consent), owner_(owner), stop_(stop) {}
K151LiveLink::~K151LiveLink() = default;

bool K151LiveLink::allowed() const {
  return owner_.load() && consent_.load() && !stop_.load() && network_.live_network_ready();
}

void K151LiveLink::expire_ticket() {
  if (saved_ && (esp_timer_get_time() >= saved_->expires || !owner_.load() ||
                 !consent_.load() || stop_.load())) saved_.reset();
}

bool K151LiveLink::open() {
  close();
  expire_ticket();
  EphemeralApiKey key;
  if (!allowed() || !network_.copy_api_key(key) || !ascii_key(key.view())) return false;
  prepare_connection(kHost);
  int connected = -1;
  std::unique_ptr<Socket> socket;
  for (int attempt = 0; attempt < kConnectAttempts && connected != 0 && allowed(); ++attempt) {
    // A failed resumption is discarded. A retry does a full, verified handshake.
    socket.reset();
    expire_ticket();
    socket = std::make_unique<Socket>(std::move(saved_));
    if (!socket->ws) return false;
    esp_transport_ssl_crt_bundle_attach(socket->tls, esp_crt_bundle_attach);
    std::string header = "x-goog-api-key: ";
    header.append(key.view()).append("\r\n");
    esp_transport_ws_config_t config{};
    config.ws_path = kPath;
    config.headers = header.c_str();
    config.propagate_control_frames = true;
    const bool configured = esp_transport_ws_set_config(socket->ws, &config) == ESP_OK;
    wipe_audio_bytes({reinterpret_cast<uint8_t*>(header.data()), header.size()});
    if (!configured) return false;
    const auto started = esp_timer_get_time();
    connected = esp_transport_connect(socket->ws, kHost, 443, kConnectTimeoutMs);
    TurnTrace::set(TurnTrace::Part::connect_ms, elapsed_ms_since(started));
    TurnTrace::set(TurnTrace::Part::connected, connected == 0);
    TurnTrace::set(TurnTrace::Part::attempts, static_cast<uint32_t>(attempt + 1));
    if (connected == 0) break;
    note_connection_error(esp_transport_get_error_handle(socket->tls));
    if (esp_transport_ws_get_upgrade_request_status(socket->ws) > 0) break;
  }
  if (!socket) return false;
  const int status = esp_transport_ws_get_upgrade_request_status(socket->ws);
  TurnTrace::set(TurnTrace::Part::http, static_cast<uint32_t>(std::max(status, 0)));
  model_check_.store(model_access_denied(status));
  const bool cleared = esp_transport_ws_set_headers(socket->ws, nullptr) == ESP_OK;
  if (connected != 0 || status != 101 || !cleared || !allowed()) return false;
#ifdef ESP_PLATFORM
  // The WebSocket header and payload are separate writes. Do not make the
  // short setup or end-of-speech message wait on the header's TCP ACK.
  const int fd = esp_transport_get_socket(socket->tls);
  const int immediate = 1;
  if (fd >= 0) (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &immediate, sizeof(immediate));
#endif
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
  // A server can accept the connection but replace the offered session.
  // Always pick up its latest ticket, without extending the original deadline.
  // SAVE can succeed without a usable ticket. Never retain that transport.
  if (esp_transport_ssl_session_ticket_operation(socket->tls, ESP_TRANSPORT_SESSION_TICKET_SAVE) != ESP_OK ||
      esp_transport_ssl_session_ticket_operation(socket->tls, ESP_TRANSPORT_SESSION_TICKET_USE) != ESP_OK)
    socket->expires = 0;
  else if (!socket->expires)
    socket->expires = esp_timer_get_time() + 300'000'000LL;
#endif
  socket_ = std::move(socket);
  return true;
}

bool K151LiveLink::send(std::string_view text) {
  if (!socket_ || !allowed()) return false;
  constexpr auto opcode = static_cast<ws_transport_opcodes_t>(
      WS_TRANSPORT_OPCODES_TEXT | WS_TRANSPORT_OPCODES_FIN);
  // The driver masks the text in place, so it must never get a constant from flash.
  auto& copy = socket_->outgoing;
  copy.assign(text);
  const auto size = static_cast<int>(copy.size());
  const bool sent = esp_transport_ws_send_raw(socket_->ws, opcode, copy.data(), size, kWriteTimeoutMs) == size;
  wipe_audio_bytes({reinterpret_cast<uint8_t*>(copy.data()), copy.size()});
  return sent;
}

LiveLink::Read K151LiveLink::read(std::vector<uint8_t>& message, unsigned wait_ms) {
  if (!socket_ || !allowed()) return Read::lost;
  auto& s = *socket_;
  // ESP-IDF 6.1 can reuse an old frame length if reading a header times out, so
  // wait for data first.
  const auto count_time = [](OpenTrace::Link part, int64_t from) {
    const auto now = esp_timer_get_time();
    OpenTrace::link[part].fetch_add(static_cast<uint32_t>(now - from));
    return now;
  };
  const auto entered = s.handed_over ? count_time(OpenTrace::worked, std::exchange(s.handed_over, 0)) : esp_timer_get_time();
  const auto ready = esp_transport_poll_read(s.ws, static_cast<int>(wait_ms));
  const auto began = count_time(OpenTrace::waited, entered);
  if (ready < 0) return Read::lost;
  if (ready == 0) return Read::nothing;
  while (allowed()) {
    const auto count = esp_transport_read(s.ws, reinterpret_cast<char*>(s.chunk.data()), s.chunk.size(),
                                          kReadTimeoutMs);
    if (count < 0 || static_cast<std::size_t>(count) > s.chunk.size()) return Read::lost;
    const auto length = static_cast<std::size_t>(count);
    if (!s.frame_left) {
      const auto opcode = esp_transport_ws_get_read_opcode(s.ws);
      if (opcode == WS_TRANSPORT_OPCODES_NONE) return count == 0 ? Read::nothing : Read::lost;
      if (opcode == WS_TRANSPORT_OPCODES_PONG) return Read::nothing;
      if (opcode == WS_TRANSPORT_OPCODES_PING) {
        constexpr auto pong = static_cast<ws_transport_opcodes_t>(
            WS_TRANSPORT_OPCODES_PONG | WS_TRANSPORT_OPCODES_FIN);
        return length <= 125 && esp_transport_ws_send_raw(s.ws, pong,
                   reinterpret_cast<char*>(s.chunk.data()), count, kWriteTimeoutMs) == count
                   ? Read::nothing : Read::lost;
      }
      // The service sends its JSON in binary frames.
      const bool first = opcode == WS_TRANSPORT_OPCODES_TEXT || opcode == WS_TRANSPORT_OPCODES_BINARY;
      if (s.continuation ? opcode != WS_TRANSPORT_OPCODES_CONT : !first) return Read::lost;
      const auto declared = esp_transport_ws_get_read_payload_len(s.ws);
      if (declared < 0 || static_cast<std::size_t>(declared) > kMaxMessageBytes - message.size())
        return Read::lost;
      s.frame_left = static_cast<std::size_t>(declared);
      s.continuation = !esp_transport_ws_get_fin_flag(s.ws);
      message.reserve(message.size() + s.frame_left);
    }
    if (length > s.frame_left || (length == 0 && s.frame_left)) return Read::lost;
    message.insert(message.end(), s.chunk.begin(), s.chunk.begin() + length);
    s.frame_left -= length;
    if (!s.frame_left && !s.continuation) {
      s.handed_over = count_time(OpenTrace::read, began);
      OpenTrace::link[OpenTrace::bytes].fetch_add(static_cast<uint32_t>(message.size()));
      OpenTrace::link[OpenTrace::messages].fetch_add(1);
      return Read::message;
    }
  }
  return Read::lost;
}

void K151LiveLink::close() {
  if (socket_ && socket_->expires && allowed() && esp_timer_get_time() < socket_->expires) {
    socket_->disconnect();
    saved_ = std::move(socket_);
  }
  socket_.reset();
}

std::optional<std::string> K151LiveLink::look_up(const LiveCall& call) const {
  if (call.name != "get_weather") return std::nullopt;
  constexpr char kFailed[] = "날씨를 확인하지 못했음";
  if (!std::isfinite(call.latitude) || !std::isfinite(call.longitude) || std::abs(call.latitude) > 90 ||
      std::abs(call.longitude) > 180 || !allowed()) return kFailed;
  std::array<char, 384> path{};
  // Two decimals are about a kilometre.
  std::snprintf(path.data(), path.size(),
                "/v1/forecast?latitude=%.2f&longitude=%.2f&timezone=auto&forecast_days=3"
                "&current=temperature_2m,apparent_temperature,precipitation,weather_code"
                "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max",
                call.latitude, call.longitude);
  esp_http_client_config_t config{};
  config.host = "api.open-meteo.com";
  config.path = path.data();
  config.transport_type = HTTP_TRANSPORT_OVER_SSL;
  config.crt_bundle_attach = esp_crt_bundle_attach;
  config.timeout_ms = kConnectTimeoutMs;
  config.disable_auto_redirect = true;
  const auto client = esp_http_client_init(&config);
  if (!client) return kFailed;
  std::string body(2048, '\0');
  int size = -1;
  if (esp_http_client_open(client, 0) == ESP_OK && esp_http_client_fetch_headers(client) >= 0 &&
      esp_http_client_get_status_code(client) == 200)
    size = esp_http_client_read_response(client, body.data(), static_cast<int>(body.size()));
  (void)esp_http_client_close(client);
  (void)esp_http_client_cleanup(client);
  if (size <= 0 || static_cast<std::size_t>(size) >= body.size()) return kFailed;
  body.resize(static_cast<std::size_t>(size));
  if (!std::ranges::all_of(body, [](unsigned char c) { return c >= 0x20 || c == '\n'; }) ||
      !valid_bounded_utf8(body, body.size())) return kFailed;
  return "Open-Meteo 예보, weather_code는 WMO 코드: " + body;
}

} // namespace stackchan::standalone
