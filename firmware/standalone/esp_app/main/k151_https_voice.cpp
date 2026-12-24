// SPDX-License-Identifier: MIT
// Fixed-host TLS, no redirect/retry, per-stage deadline and capped reply.
// Compile-only: app_main never calls post_once or starts a network stack.
#include "k151_https_voice.hpp"
#include "k151_connection_note.hpp"
#include "audio_wipe.hpp"
#include "speech_wav.hpp"
#include "live_io_gate.hpp"
#include "turn_trace.hpp"
#include <algorithm>
#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_timer.h>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace stackchan::standalone {
namespace {
bool refused(uint32_t line = __builtin_LINE()) {
  return TurnTrace::refuse(TurnTrace::Part::transport, line);
}
constexpr char kHost[]="api.openai.com";
constexpr int64_t kStageMs=30000;
// lwIP resends a lost first packet only after 1.5 s, so connecting needs longer
// than a single read or write. The stage deadline still bounds the whole request.
constexpr int kConnectTimeoutMs=6000;
constexpr int kIoTimeoutMs=1500;
constexpr int kConnectAttempts=3;
constexpr int64_t kStallMs=5000;
constexpr std::time_t kEarliestTrustedEpoch=1700000000;

struct Headers { std::string media; bool duplicate=false; };
bool iequals(const char* a,const char* b){
 if(!a||!b)return false;
 for(size_t i=0;;++i){
  char x=a[i],y=b[i];
  if(x>='A'&&x<='Z')x=static_cast<char>(x-'A'+'a');
  if(y>='A'&&y<='Z')y=static_cast<char>(y-'A'+'a');
  if(x!=y)return false;
  if(x==0)return true;
 }
}
esp_err_t on_header(esp_http_client_event_t* e){
 if(e&&e->event_id==HTTP_EVENT_ERROR)note_connection_error(e->data);
 if(e&&e->event_id==HTTP_EVENT_ON_CONNECTED){
  TurnTrace::set(TurnTrace::Part::connected,1);
 }
 if(!e||e->event_id!=HTTP_EVENT_ON_HEADER||!e->user_data||
    !iequals(e->header_key,"content-type"))return ESP_OK;
 auto* h=static_cast<Headers*>(e->user_data);
 if(!h->media.empty()||!e->header_value||
    std::strlen(e->header_value)>128){h->duplicate=true;return ESP_OK;}
 h->media=e->header_value;
 return ESP_OK;
}
bool secret_safe(std::string_view s){
 if(s.empty()||s.size()>220)return false;
 for(unsigned char c:s)if(c<=0x20||c>=0x7f)return false;
 return true;
}
int64_t monotonic_ms(){return esp_timer_get_time()/1000;}
struct Client {
 esp_http_client_handle_t ptr=nullptr;
 ~Client(){if(ptr){(void)esp_http_client_close(ptr);(void)esp_http_client_cleanup(ptr);}}
};
enum class Sent { all, stalled, revoked };
Sent send_exact(esp_http_client_handle_t c,const char* buf,size_t n,
                LiveIoGate& gate){
 size_t at=0;
 auto moved=monotonic_ms();
 while(at<n){
  const auto now=monotonic_ms();
  if(!gate.allowed(static_cast<uint64_t>(now)))return Sent::revoked;
  if(now-moved>=kStallMs)return Sent::stalled;
  const int want=static_cast<int>(std::min(n-at,size_t(1024)));
  const int sent=esp_http_client_write(c,buf+at,want);
  // Zero means the send queue stayed full for one I/O timeout and nothing was
  // taken. On a weak link that is a pause.
  if(sent==0)continue;
  if(sent<0||sent>want)return Sent::stalled;
  moved=monotonic_ms();
  at+=static_cast<size_t>(sent);
  TurnTrace::add(TurnTrace::Part::sent,static_cast<uint32_t>(sent));
 }
 return Sent::all;
}
}  // namespace
const char* K151HttpsVoicePort::compiled_link_marker(){
 return "OpenAI fixed-host TLS/HTTP adapter linked; no connection at startup";
}
bool K151HttpsVoicePort::post_once(
 const Request& req,std::string_view api_key,
 const std::function<bool()>& live_network_ready,
 const std::atomic_bool& owner,const std::atomic_bool& stop,
 const std::function<bool()>& paid_stage_permit, Reply& out) const {
 out={};
 if(!live_network_ready||!live_network_ready()||!owner.load()||stop.load()||
    !secret_safe(api_key)||!paid_stage_permit||
    std::time(nullptr)<kEarliestTrustedEpoch)return refused();
 if(!req.prepared_json.empty()&&(req.endpoint!=httpwire::Endpoint::responses||
    req.prepared_json.size()>httpwire::kMaxPreparedJsonBytes))return refused();
 std::string body;
 std::optional<httpwire::MultipartPlan> multipart;
 std::vector<uint8_t> audio;
 struct WipeAudio {
  std::vector<uint8_t>& bytes;
  ~WipeAudio(){wipe_audio_bytes(bytes);}
 } wipe_audio{audio};
 switch(req.endpoint){
  case httpwire::Endpoint::transcription:
   if(!req.text.empty()||!req.voice.empty())return refused();
   if(req.pcm24k.size()>httpwire::kMaxRecordFrames)return refused();
   audio=speech_wav(req.pcm24k);
   multipart=httpwire::transcription_body(req.model,audio.size());
   if(!multipart)return refused();
   break;
  case httpwire::Endpoint::responses:{
   if(!req.pcm24k.empty()||!req.voice.empty())return refused();
   if(!req.prepared_json.empty()){body=std::string(req.prepared_json);break;}
   auto json=httpwire::responses_body(req.model,req.text);
   if(!json)return refused();
   body=std::move(*json);break;
  }
  case httpwire::Endpoint::speech:{
   if(!req.pcm24k.empty())return refused();
   auto json=httpwire::speech_body(req.model,req.voice,req.text);
   if(!json)return refused();
   body=std::move(*json);break;
  }
  default:return refused();
 }
 const size_t size=multipart?multipart->length:body.size();
 if(size==0||size>INT_MAX)return refused();
 const int64_t start=monotonic_ms();
 if(start<0||start>INT64_MAX-kStageMs)return refused();
 const int64_t until=start+kStageMs;
 LiveIoGate gate(live_network_ready,owner,stop,static_cast<uint64_t>(until));
 if(!gate.allowed(static_cast<uint64_t>(start)))return refused();
 // A stage may have reached the server even if later I/O fails:
 // consume exactly once BEFORE opening a socket, never retry or refund.
 if(!paid_stage_permit())return refused();
 Headers headers;
 esp_http_client_config_t cfg={};
 cfg.host=kHost;
 cfg.path=httpwire::path(req.endpoint);
 cfg.port=443;
 cfg.method=HTTP_METHOD_POST;
 cfg.transport_type=HTTP_TRANSPORT_OVER_SSL;
 cfg.crt_bundle_attach=esp_crt_bundle_attach;
 cfg.skip_cert_common_name_check=false;
 cfg.disable_auto_redirect=true;
 cfg.max_authorization_retries=-1;
 cfg.keep_alive_enable=false;
 cfg.timeout_ms=kConnectTimeoutMs;
 cfg.event_handler=on_header;
 cfg.user_data=&headers;
 Client c{esp_http_client_init(&cfg)};
 if(!c.ptr)return refused();
 std::array<char,230> auth{};
 constexpr std::string_view prefix="Bearer ";
 std::copy(prefix.begin(),prefix.end(),auth.begin());
 std::copy(api_key.begin(),api_key.end(),auth.begin()+prefix.size());
 const bool authorized=esp_http_client_set_header(c.ptr,"Authorization",auth.data())==ESP_OK;
 std::fill(auth.begin(),auth.end(),'\0');
 if(!authorized||esp_http_client_set_header(c.ptr,"Content-Type",
      multipart?multipart->content_type.c_str():"application/json")!=ESP_OK||
    esp_http_client_set_header(c.ptr,"Accept",
      req.endpoint==httpwire::Endpoint::speech?
        "application/octet-stream":"application/json")!=ESP_OK)return refused();
 // The request carries its length, so the server cannot act on a part of it. Until
 // the last byte is handed over, a lost or stuck connection may be replaced
 // without being charged twice. After that nothing is sent again.
 prepare_connection(kHost);
 const auto send_body=[&]{
  if(!multipart)return send_exact(c.ptr,body.data(),body.size(),gate);
  auto sent=send_exact(c.ptr,multipart->prefix.data(),multipart->prefix.size(),gate);
  if(sent==Sent::all)
   sent=send_exact(c.ptr,reinterpret_cast<const char*>(audio.data()),audio.size(),gate);
  if(sent==Sent::all)
   sent=send_exact(c.ptr,multipart->suffix.data(),multipart->suffix.size(),gate);
  return sent;
 };
 bool delivered=false;
 for(int attempt=0;attempt<kConnectAttempts&&!delivered;++attempt){
  if(!gate.allowed(static_cast<uint64_t>(monotonic_ms())))return refused();
  if(attempt>0&&(esp_http_client_close(c.ptr)!=ESP_OK||
     esp_http_client_set_timeout_ms(c.ptr,kConnectTimeoutMs)!=ESP_OK))return refused();
  const auto connecting=esp_timer_get_time();
  const bool opened=esp_http_client_open(c.ptr,static_cast<int>(size))==ESP_OK;
  TurnTrace::set(TurnTrace::Part::connect_ms,elapsed_ms_since(connecting));
  TurnTrace::add(TurnTrace::Part::connecting_ms,elapsed_ms_since(connecting));
  TurnTrace::set(TurnTrace::Part::attempts,static_cast<uint32_t>(attempt+1));
  if(!opened)continue;
  if(esp_http_client_set_timeout_ms(c.ptr,kIoTimeoutMs)!=ESP_OK)return refused();
  const auto sent=send_body();
  if(sent==Sent::revoked)return refused();
  delivered=sent==Sent::all;
 }
 if(!delivered)return refused();
 int64_t declared;
 do {
  if(!gate.allowed(static_cast<uint64_t>(monotonic_ms())))return refused();
  // ESP-IDF retains the parser and connection after a receive timeout.
  declared=esp_http_client_fetch_headers(c.ptr);
 } while(declared==-ESP_ERR_HTTP_EAGAIN);
 if(declared<0||esp_http_client_get_transport_type(c.ptr)!=HTTP_TRANSPORT_OVER_SSL||
    !gate.allowed(static_cast<uint64_t>(monotonic_ms())))return refused();
 out.status=esp_http_client_get_status_code(c.ptr);
 TurnTrace::set(TurnTrace::Part::http,static_cast<uint32_t>(std::max(out.status,0)));
 if(headers.duplicate||out.status!=200)return refused();
 const bool chunked=esp_http_client_is_chunked_response(c.ptr);
 std::optional<size_t> length;
 if(!chunked&&declared>0)length=static_cast<size_t>(declared);
 httpwire::BoundedReply receiver(req.endpoint);
 if(!receiver.begin(200,headers.media,length,chunked))return refused();
 std::array<char,1024> chunk{};
 for(;;){
  if(!gate.allowed(static_cast<uint64_t>(monotonic_ms())))return refused();
  const int count=esp_http_client_read(c.ptr,chunk.data(),chunk.size());
  if(count==-ESP_ERR_HTTP_EAGAIN)continue;
  if(count<0||count>static_cast<int>(chunk.size()))return refused();
  if(count==0)break;
  if(!receiver.append(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(chunk.data()),static_cast<size_t>(count))))return refused();
 }
 if(!gate.allowed(static_cast<uint64_t>(monotonic_ms()))||
    !receiver.finish(esp_http_client_is_complete_data_received(c.ptr)))return refused();
 out.body=receiver.take_bytes();
 out.received_ms=static_cast<uint64_t>(monotonic_ms());
 return true;
}
}  // namespace stackchan::standalone
