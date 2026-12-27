// SPDX-License-Identifier: MIT
// Real decoder and TLS WebSocket adapter for the speech-to-speech service, with synthetic SDK I/O.
#include "k151_live_link.hpp"
#include "k151_voice_decode.hpp"

#undef NDEBUG
#include <cJSON.h>
#include <cassert>
#include <cstring>
#include <esp_http_client.h>
#include <esp_transport_ws.h>
#include <iostream>

using namespace stackchan::standalone;
struct esp_transport {};
struct esp_http_client {};

namespace {
struct Frame {
  std::string data;
  ws_transport_opcodes_t opcode = WS_TRANSPORT_OPCODES_BINARY;
  bool fin = true;
  int declared = -1;
};
esp_transport tls, ws;
int64_t clock_us = 1;
int fresh = 0, upgrades = 0;
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
bool ticket_available = false;
int saves = 0;
#endif
esp_http_client http;
std::vector<Frame> frames;
std::size_t at = 0;
Frame current;
int connects = 0, lost_connects = 0, status = 101, closes = 0, destroys = 0, pongs = 0;
bool ready = true, key_seen = false, headers_cleared = false, short_write = false;
std::string last_sent, weather = R"({"current":{"temperature_2m":3.1}})", weather_path;
int weather_status = 200;
std::atomic_bool consent{true}, owner{true}, stop{false};
constexpr std::string_view kKey = "synthetic-key-0123456789";

std::span<const uint8_t> bytes(std::string_view s) {
  return {reinterpret_cast<const uint8_t*>(s.data()), s.size()};
}
void reset(std::vector<Frame> next) {
  frames = std::move(next);
  at = 0;
  connects = lost_connects = closes = destroys = pongs = 0;
  status = 101;
  key_seen = headers_cleared = short_write = false;
}
}

extern "C" {
int64_t esp_timer_get_time() { return clock_us; }
esp_err_t esp_crt_bundle_attach(void*) { return ESP_OK; }
esp_transport_handle_t esp_transport_ssl_init() { ++fresh; return &tls; }
esp_transport_handle_t esp_transport_ws_init(esp_transport_handle_t parent) { assert(parent == &tls); ++upgrades; return &ws; }
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
esp_err_t esp_transport_ssl_session_ticket_operation(esp_transport_handle_t handle,
                                                      esp_transport_session_ticket_operation_t op) {
  assert(handle == &tls);
  if (op == ESP_TRANSPORT_SESSION_TICKET_SAVE) ++saves;
  return op == ESP_TRANSPORT_SESSION_TICKET_SAVE || ticket_available ? ESP_OK : -1;
}
#endif
void esp_transport_ssl_crt_bundle_attach(esp_transport_handle_t, esp_err_t (*)(void*)) {}
esp_err_t esp_transport_ws_set_config(esp_transport_handle_t, const esp_transport_ws_config_t* config) {
  // The key is never part of the address.
  assert(std::string_view(config->ws_path).ends_with("v1beta.GenerativeService.BidiGenerateContent"));
  assert(config->propagate_control_frames && !config->auth);
  key_seen = std::string_view(config->headers) == "x-goog-api-key: " + std::string(kKey) + "\r\n";
  return ESP_OK;
}
esp_err_t esp_transport_ws_set_headers(esp_transport_handle_t, const char* value) {
  headers_cleared = value == nullptr;
  return ESP_OK;
}
int esp_transport_connect(esp_transport_handle_t handle, const char* host, int port, int) {
  assert(handle == &ws && port == 443 && std::string_view(host) == "generativelanguage.googleapis.com");
  return ++connects <= lost_connects ? -1 : status == 101 ? 0 : -1;
}
int esp_transport_ws_get_upgrade_request_status(esp_transport_handle_t) {
  return connects > lost_connects ? status : -1;
}
int esp_transport_poll_read(esp_transport_handle_t, int) { return at < frames.size() ? 1 : 0; }
int esp_transport_read(esp_transport_handle_t, char* out, int size, int) {
  if (at == frames.size()) return -1;
  current = frames[at++];
  assert(current.data.size() <= static_cast<std::size_t>(size));
  std::memcpy(out, current.data.data(), current.data.size());
  return static_cast<int>(current.data.size());
}
ws_transport_opcodes_t esp_transport_ws_get_read_opcode(esp_transport_handle_t) { return current.opcode; }
int esp_transport_ws_get_read_payload_len(esp_transport_handle_t) {
  return current.declared < 0 ? static_cast<int>(current.data.size()) : current.declared;
}
bool esp_transport_ws_get_fin_flag(esp_transport_handle_t) { return current.fin; }
int esp_transport_ws_send_raw(esp_transport_handle_t, ws_transport_opcodes_t opcode, const char* data, int size, int) {
  if ((opcode & 15) == WS_TRANSPORT_OPCODES_PONG) ++pongs;
  else last_sent.assign(data, static_cast<std::size_t>(size));
  // Like the real driver, which masks the text in place and restores it.
  volatile char* const masked = const_cast<char*>(data);
  masked[0] = static_cast<char>(masked[0] ^ 1);
  masked[0] = static_cast<char>(masked[0] ^ 1);
  return short_write ? size - 1 : size;
}
int esp_transport_close(esp_transport_handle_t) { return ++closes, 0; }
esp_err_t esp_transport_destroy(esp_transport_handle_t) { return ++destroys, ESP_OK; }
void* esp_transport_get_error_handle(esp_transport_handle_t) { return nullptr; }

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t* config) {
  assert(std::string_view(config->host) == "api.open-meteo.com" && config->crt_bundle_attach &&
         config->transport_type == HTTP_TRANSPORT_OVER_SSL && config->disable_auto_redirect);
  weather_path = config->path;
  return &http;
}
esp_err_t esp_http_client_open(esp_http_client_handle_t, int) { return ESP_OK; }
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t) { return 0; }
int esp_http_client_get_status_code(esp_http_client_handle_t) { return weather_status; }
int esp_http_client_read_response(esp_http_client_handle_t, char* out, int size) {
  const auto n = std::min(weather.size(), static_cast<std::size_t>(size));
  std::memcpy(out, weather.data(), n);
  return static_cast<int>(n);
}
esp_err_t esp_http_client_close(esp_http_client_handle_t) { return ESP_OK; }
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t) { return ESP_OK; }
}

namespace stackchan::standalone {
K151WifiTimePort::~K151WifiTimePort() = default;
bool K151WifiTimePort::live_network_ready() const { return ready; }
bool K151WifiTimePort::copy_api_key(EphemeralApiKey& out) const { return out.load(kKey); }
void prepare_connection(const char*) {}
void note_connection_error(void*) {}
uint32_t elapsed_ms_since(int64_t) { return 0; }
}

static void decoder() {
  K151LiveDecoder decode;
  LiveMessage m;
  std::vector<int16_t> pcm;
  // Shapes that the service really sent on 2026-12-25.
  assert(decode.decode(bytes("{}\n"), m, pcm) && !m.setup_complete && pcm.empty());
  assert(decode.decode(bytes("{\n  \"setupComplete\": {}\n}\n"), m, pcm) && m.setup_complete);
  assert(decode.decode(bytes(R"({"voiceActivity":{"type":"ACTIVITY_START","audioOffset":"2.795187500s"}})"), m, pcm) && m.voice);
  assert(decode.decode(bytes(R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"mimeType":"audio/pcm;rate=24000","data":"AID/fw=="}}],"role":"model"}}})"), m, pcm));
  assert(pcm.size() == 2 && pcm[0] == -32768 && pcm[1] == 32767);
  assert(decode.decode(bytes(R"({"serverContent":{"inputTranscription":{"text":"날씨 어때?"}}})"), m, pcm) && m.heard == "날씨 어때?");
  assert(decode.decode(bytes(R"({"serverContent":{"outputTranscription":{"text":"맑아요."}}})"), m, pcm) && m.said == "맑아요.");
  assert(decode.decode(bytes(R"({"toolCallCancellation":{"ids":["a"]}})"), m, pcm) &&
         m.cancelled == std::vector<std::string>{"a"});
  assert(decode.decode(bytes(R"({"serverContent":{"turnComplete":true},"usageMetadata":{"totalTokenCount":3}})"), m, pcm) && m.turn_complete);
  assert(decode.decode(bytes(R"({"goAway":{"timeLeft":"50s"}})"), m, pcm) && m.going_away);
  assert(decode.decode(bytes(R"({"toolCall":{"functionCalls":[{"name":"set_timer","args":{"seconds":10},"id":"call_1"},{"name":"get_weather","args":{"place":"서울","latitude":37.5,"longitude":127},"id":"call_2"},{"name":"forget_all","id":"call_3"}]}})"), m, pcm));
  assert(m.calls.size() == 3 && m.calls[0].number == 10 && m.calls[1].text == "서울" && m.calls[1].latitude == 37.5);
  for (const char* bad : {"", "[]", "{", R"({"error":{"code":1011}})",
                          R"({"toolCall":{"functionCalls":[{"name":"a b","id":"x"}]}})",
                          R"({"toolCall":{"functionCalls":[{"name":"ok"}]}})",
                          R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"mimeType":"audio/mp3","data":"AAAA"}}]}}})",
                          R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"mimeType":"audio/pcm;rate=24000","data":"A*AA"}}]}}})"})
    assert(!decode.decode(bytes(bad), m, pcm));
}

static void setup_is_json() {
  struct Kv final : AtomicKv {
    ReadValue read(std::string_view, size_t) override { return {ReadCode::missing, {}}; }
    bool commit(std::string_view, std::span<const uint8_t>) override { return true; }
  } kv;
  GptAgent agent;
  agent.attach(kv);
  const auto body = agent.live_setup("gemini-4-live", "Puck", 1000, 1798087080);
  assert(body);
  auto* root = cJSON_Parse(body->c_str());
  const auto* setup = cJSON_GetObjectItem(root, "setup");
  assert(std::string_view(cJSON_GetObjectItem(setup, "model")->valuestring) == "models/gemini-4-live");
  const auto* list = cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(setup, "tools"), 0), "functionDeclarations");
  assert(cJSON_GetArraySize(list) == 10);
  cJSON_Delete(root);
  // Every function that the model is offered can be run.
  for (const char* name : {"set_timer", "cancel_timer", "remember", "forget", "forget_all", "set_volume", "set_habit", "end_conversation"}) {
    assert(body->find("\"name\":\"" + std::string(name) + "\"") != std::string::npos);
    LiveCall call{"x", name, "", 0, 0, 0};
    assert(agent.live_call(call, "기억 소리", 1000).find("할 수 없는") == std::string::npos);
  }
  agent.live_question(); // The previous tool ended the conversation.
  assert(agent.live_call({"x", "launch", "", 0, 0, 0}, "", 1000).find("할 수 없는") != std::string::npos);
  std::cout << *body << '\n';
}

static void link() {
  K151WifiTimePort network;
  K151LiveLink link(network, consent, owner, stop);
  std::vector<uint8_t> got;
  const auto text = [&] { return std::string(got.begin(), got.end()); };
  assert(!link.send("x") && link.read(got, 0) == LiveLink::Read::lost);

  const std::string big(1000, 'a');
  reset({{big, WS_TRANSPORT_OPCODES_BINARY, true, 1500}, {big.substr(0, 500), WS_TRANSPORT_OPCODES_BINARY, true, 1500},
         {"hi", WS_TRANSPORT_OPCODES_PING}, {"{\"a", WS_TRANSPORT_OPCODES_TEXT, false}, {"\":1}", WS_TRANSPORT_OPCODES_CONT}});
  assert(link.open() && key_seen && headers_cleared && connects == 1);
  assert(link.send("hello") && last_sent == "hello"); // A constant, like the start mark.
  assert(link.read(got, 0) == LiveLink::Read::message && got.size() == 1500);
  got.clear();
  assert(link.read(got, 0) == LiveLink::Read::nothing && pongs == 1 && got.empty());
  assert(link.read(got, 0) == LiveLink::Read::message && text() == "{\"a\":1}");
  assert(link.read(got, 0) == LiveLink::Read::nothing);
  short_write = true;
  assert(!link.send("hello"));
  link.close();
  assert(destroys == 2 && !link.send("x"));

  reset({{"x", WS_TRANSPORT_OPCODES_BINARY, true, 1024 * 1024}}); // Too large.
  got.clear();
  assert(link.open() && link.read(got, 0) == LiveLink::Read::lost);
  reset({{"", WS_TRANSPORT_OPCODES_CLOSE}});
  assert(link.open() && link.read(got, 0) == LiveLink::Read::lost);
  reset({});
  lost_connects = 2; // Two lost first packets.
  assert(link.open() && connects == 3 && !link.model_check());
  reset({});
  status = 403;
  assert(!link.open() && connects == 1 && link.model_check());
  reset({});
  stop = true;
  assert(!link.open() && connects == 0);
  stop = false;
  assert(link.open());
  ready = false; // Wi-Fi lost.
  assert(!link.send("x") && link.read(got, 0) == LiveLink::Read::lost && !link.open());
  ready = true;

  assert(!link.look_up({"1", "set_timer", "", 5, 0, 0}));
  assert(link.look_up({"1", "get_weather", "서울", 0, 37.5665, 126.978})->find("3.1") != std::string::npos);
  assert(weather_path.find("latitude=37.57&longitude=126.98&") != std::string::npos);
  const auto failed = [&](double latitude) {
    return link.look_up({"1", "get_weather", "", 0, latitude, 0})->find("못했음") != std::string::npos;
  };
  assert(failed(91) && failed(std::nan("")));
  weather_status = 500;
  assert(failed(10));
  weather_status = 200;
  weather.assign(4000, ' ');
  assert(failed(10));
}

int main() {
  decoder();
  setup_is_json();
  link();
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
  reset({});
  K151WifiTimePort network;
  K151LiveLink test(network, consent, owner, stop);
  ticket_available = true;
  fresh = upgrades = saves = 0;
  assert(test.open());
  test.close();
  assert(closes == 1 && destroys == 1 && !test.send("x"));
  clock_us += 299'000'000;
  assert(test.open() && fresh == 1 && upgrades == 2 && saves == 2);
  test.close();
  clock_us += 1'000'000;
  test.expire_ticket();
  assert(destroys == 3); // Each WebSocket plus the expired TLS transport.
  assert(test.open() && fresh == 2);
  test.close();
  lost_connects = connects + 1;
  assert(test.open() && fresh == 3 && upgrades == 5);
  test.close();
  consent = false;
  test.expire_ticket();
  assert(!test.open());
  consent = true;
  assert(test.open() && fresh == 4);
  test.close();
  ticket_available = false;
  assert(test.open() && fresh == 4);
  test.close();
  assert(test.open() && fresh == 5);
#endif
}
