// SPDX-License-Identifier: MIT
#include "k151_lan_voice.hpp"
#include "k151_lan_update.hpp"
#ifdef STACKCHAN_K151_LAN_VOICE
#include "lan_voice.hpp"
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lwip/sockets.h>
#include <psa/crypto.h>
#include <ctime>
#include <memory>
#include <unistd.h>

extern const uint8_t voice_keys[] asm("_binary_jarvis_voice_start");

namespace stackchan::standalone::lan::voice {
namespace {
uint64_t ms() { return static_cast<uint64_t>(esp_timer_get_time()/1000); }
constexpr auto caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
struct Buffers {
  std::array<uint8_t,max_frame+30> wire;
  std::array<uint8_t,max_frame> plain;
  std::array<int16_t,2040> pcm;
};
struct Channel {
  int fd = -1;
  psa_key_id_t rx = 0, tx = 0;
  Buffers* buf = nullptr;
  Request req;
  uint64_t until = 0;
  uint32_t incoming = 0, outgoing = 0, used = 0;
  // Domain, robot challenge, client hello nonce (zero for hello itself), sequence.
  std::array<uint8_t,36> aad{};

  void close_client() {
    if (fd >= 0) { close(fd); fd = -1; }
    if (buf) {
      wipe_audio_bytes(buf->plain);
      wipe_pcm(buf->pcm);
    }
    incoming = outgoing = used = 0;
    aad.fill(0);
  }
  bool transfer(uint8_t* data, size_t count, bool send_data) {
    while (count && ms() < until) {
      const auto n = send_data ? send(fd, data, count, 0) : recv(fd, data, count, 0);
      if (n <= 0) return false;
      data += n;
      count -= n;
    }
    return count == 0;
  }
  size_t receive() {
    auto* w = buf->wire.data();
    if (!transfer(w,2,false)) return 0;
    const size_t n = w[0]*256U + w[1];
    if (!n || n > max_frame || !transfer(w+2,n+28,false)) return 0;
    std::memcpy(aad.data(),"JVQ1",4);
    put(aad.data()+32,incoming);
    size_t got = 0;
    if (psa_aead_decrypt(rx, PSA_ALG_GCM, w+2,12,aad.data(),aad.size(),w+14,n+16,
                         buf->plain.data(),max_frame,&got) != PSA_SUCCESS || got != n) return 0;
    if (incoming == 0) std::copy_n(w+2,12,aad.begin()+20);
    ++incoming;
    return n;
  }
  bool write(size_t n) {
    if (!n || n > max_frame) return false;
    auto* w = buf->wire.data();
    w[0] = uint8_t(n >> 8);
    w[1] = uint8_t(n);
    std::memcpy(aad.data(),"JVA1",4);
    put(aad.data()+32,outgoing++);
    size_t wrote = 0;
    return psa_generate_random(w+2,12) == PSA_SUCCESS &&
        psa_aead_encrypt(tx,PSA_ALG_GCM,w+2,12,aad.data(),aad.size(),buf->plain.data(),n,
                         w+14,max_frame+16,&wrote) == PSA_SUCCESS && wrote == n+16 &&
        transfer(w,wrote+14,true);
  }
  void error(Error code) {
    buf->plain[0] = 'X';
    buf->plain[1] = uint8_t(code);
    (void)write(2);
  }
  std::span<int16_t> block() { return buf->pcm; }
  bool audio(std::span<const int16_t> samples) {
    if (samples.empty() || samples.size_bytes() >= max_frame) return false;
    buf->plain[0] = 'P';
    std::memcpy(buf->plain.data()+1, samples.data(), samples.size_bytes());
    return write(samples.size_bytes()+1);
  }
  bool finish(uint32_t count, uint32_t first, std::string_view heard, std::string_view said) {
    if (heard.size() > 2000 || said.size() > 2000) return false;
    auto* p = buf->plain.data();
    p[0]='F';
    put(p+1,count);
    put(p+5,first);
    put(p+9,used);
    put(p+13,uint32_t(heard.size()<<16 | said.size()));
    if (!heard.empty()) std::memcpy(p+17,heard.data(),heard.size());
    if (!said.empty()) std::memcpy(p+17+heard.size(),said.data(),said.size());
    return write(17+heard.size()+said.size());
  }
};

int listener = -1;
Channel peer;
#ifdef STACKCHAN_K151_LAN_UPDATE
int install_listener = -1;
Channel installer;
update::Request proposal;
#endif
Channel* active = &peer;
// The diagnostic worker owns the socket up to the authenticated header. The
// owner task takes exclusive possession from handoff until close_client().
std::atomic_bool handoff{false};

bool import_key(const uint8_t* bytes, psa_key_usage_t use, psa_key_id_t& out) {
  psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
  psa_set_key_usage_flags(&a,use);
  psa_set_key_algorithm(&a,PSA_ALG_GCM);
  psa_set_key_type(&a,PSA_KEY_TYPE_AES);
  psa_set_key_bits(&a,256);
  const auto result = psa_import_key(&a,bytes,32,&out);
  psa_reset_key_attributes(&a);
  return result == PSA_SUCCESS;
}

bool ready(LiveTalk& link, uint64_t earliest, const std::function<bool()>& allowed) {
  return wait_ready(earliest, ms, []{vTaskDelay(pdMS_TO_TICKS(5));}, allowed,
                    [&]{return link.usable();},
                    [&]{return link.phase()==LiveTalk::Phase::open;});
}

Error one_turn(LiveTalk* link, PersistentGuard& ledger, const std::function<bool()>& allowed,
               uint64_t& next_at) {
  const auto budget = [&] { return ledger.standby_wait_seconds(std::time(nullptr)) == 0U; };
  peer.until = ms()+10000;
  // R authorizes the paired laptop to fill the local buffer. On the first
  // turn, overlap this transfer with the network task's isolated Live setup.
  peer.buf->plain[0]='R';
  if (!peer.write(1)) return Error::offline;
  if (peer.req.synthesizing) {
    const timeval synthesis{5,0}, normal{2,0};
    if (setsockopt(peer.fd,SOL_SOCKET,SO_RCVTIMEO,&synthesis,sizeof(synthesis)) != 0 ||
        peer.receive()!=4 || !peer.req.length(std::span(peer.buf->plain).first<4>()) ||
        setsockopt(peer.fd,SOL_SOCKET,SO_RCVTIMEO,&normal,sizeof(normal)) != 0)
      return Error::input;
    peer.until = ms()+10000;
  }
  const auto count = peer.req.samples;
  std::unique_ptr<int16_t, decltype(&heap_caps_free)> storage(
      static_cast<int16_t*>(heap_caps_calloc(count,sizeof(int16_t),caps)), &heap_caps_free);
  if (!storage) return Error::resources;
  std::span<int16_t> pcm(storage.get(),count);
  ScopedPcmWipe wipe{pcm};
  LocalQuestion question(pcm);
  auto* bytes = reinterpret_cast<uint8_t*>(pcm.data());
  uint64_t start = 0;
  for (size_t offset=0; offset<pcm.size_bytes();) {
    if (!allowed()) return Error::offline;
    const auto n = peer.receive();
    if (n != std::min(max_frame,pcm.size_bytes()-offset)) return Error::input;
    std::memcpy(bytes+offset,peer.buf->plain.data(),n);
    offset += n;
    if (offset==pcm.size_bytes()) start=ms();
    if (!peer.req.echo && !question.advance(offset/sizeof(int16_t))) return Error::input;
  }
  if (!allowed() || ms() >= peer.until) return Error::offline;
  peer.used = ledger.live_questions();
  if (peer.req.echo) {
    for (size_t i=0;i<count;) {
      const auto n=std::min(peer.block().size(),count-i);
      if (!allowed() || !peer.audio(pcm.subspan(i,n))) return Error::offline;
      i+=n;
    }
    return peer.finish(count,0,{},{}) ? Error::ok : Error::offline;
  }
  const auto recorded=question.complete();
  if (recorded.empty()) return Error::input;
  // The response clock starts at receipt of the complete authenticated question.
  // An already failed connection is skipped. The free-tier charge still precedes
  // the first audio and is never retried after it may have reached the service.
  if (!link || !ready(*link,next_at,allowed)) return Error::offline;
  if (!budget() || !allowed()) return Error::limit;
  if (!ledger.charge_live(std::time(nullptr), allowed(), allowed())) return Error::limit;
  next_at = ms() + series_spacing_ms(peer.req.turns);
  peer.used = ledger.live_questions();
  if (!allowed()) return Error::offline;
  peer.until = start+44000;
  auto& talk = *link;
  if (!talk.submit_recording(recorded)) return Error::offline;
  wipe_pcm(pcm);
  return answer(talk,peer,start,ms,[]{ vTaskDelay(pdMS_TO_TICKS(5)); },allowed);
}

Error exchange(K151LiveConversation& live, PersistentGuard& ledger, const std::function<bool()>& allowed) {
  if (!allowed() || !live.wireless_idle() || ms() >= peer.until) return Error::busy;
  const auto budget = [&] { return ledger.standby_wait_seconds(std::time(nullptr)) == 0U; };
  if (!peer.req.echo && !budget()) return Error::limit;
  // Open only after the paired hello and the same owner/time/budget checks as
  // an ordinary question. No audio, message history or tools are sent here.
  // Always close on transport failure, cancellation, exhausted budget or success.
  struct SessionScope {
    LiveTalk* talk = nullptr;
    ~SessionScope() { if (talk) talk->close(); }
  } session;
  if (!peer.req.echo) {
    auto setup = isolated_setup(live.wireless_model());
    if (setup.empty() || !allowed() || !budget()) return Error::limit;
    session.talk = &live.wireless_talk();
    session.talk->prefer_small(false);
    session.talk->open(std::move(setup));
  }
  const auto began = ms();
  uint64_t next_at = 0;
  for (size_t i=0; i<peer.req.turns; ++i) {
    // Only S/B need synthesis overlap. Keep Q's original setup-ready
    // acknowledgement so a raw PCM client can time service admission.
    if (session.talk && (i || !peer.req.synthesizing)) {
      if (!ready(*session.talk,next_at,allowed)) return Error::offline;
      if (!budget()) return Error::limit;
    }
    if (!allowed() || ms()-began >= series_deadline_ms(peer.req.turns)) return Error::offline;
    if (i) peer.req.samples = 0;
    const auto result = one_turn(session.talk,ledger,allowed,next_at);
    if (result != Error::ok) return result;
  }
  return Error::ok;
}
} // namespace

static int listen_on(uint16_t number) {
  int fd = socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
  if (fd<0) return -1;
  sockaddr_in addr{};
  addr.sin_family=AF_INET;
  addr.sin_port=htons(number);
  addr.sin_addr.s_addr=htonl(INADDR_ANY);
  if (bind(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr)) != 0 || listen(fd,1) != 0) {
    close(fd);
    return -1;
  }
  return fd;
}

void start() {
  if (listener >= 0 || std::equal(voice_keys,voice_keys+32,voice_keys+32)) return;
  peer.buf = static_cast<Buffers*>(heap_caps_calloc(1,sizeof(Buffers),caps));
  if (!peer.buf || !import_key(voice_keys,PSA_KEY_USAGE_DECRYPT,peer.rx) ||
      !import_key(voice_keys+32,PSA_KEY_USAGE_ENCRYPT,peer.tx)) { stop(); return; }
  listener = listen_on(tcp_port);
  if (listener<0) { stop(); return; }
#ifdef STACKCHAN_K151_LAN_UPDATE
  // One owner and one in-flight operation. The two ports never share keys.
  installer.buf=peer.buf;
  const auto* k=update::material;
  if (k[64]==4 && !std::equal(k,k+32,k+32) && !std::equal(k,k+64,voice_keys) &&
      import_key(k,PSA_KEY_USAGE_DECRYPT,installer.rx) &&
      import_key(k+32,PSA_KEY_USAGE_ENCRYPT,installer.tx))
    install_listener=listen_on(update::port);
#endif
}

void stop() {
#ifdef STACKCHAN_K151_LAN_UPDATE
  installer.close_client();
  installer.buf=nullptr;
  if (install_listener>=0) { close(install_listener); install_listener=-1; }
  if (installer.rx) { (void)psa_destroy_key(installer.rx); installer.rx=0; }
  if (installer.tx) { (void)psa_destroy_key(installer.tx); installer.tx=0; }
#endif
  peer.close_client();
  handoff.store(false);
  if (listener>=0) { close(listener); listener=-1; }
  if (peer.rx) { (void)psa_destroy_key(peer.rx); peer.rx=0; }
  if (peer.tx) { (void)psa_destroy_key(peer.tx); peer.tx=0; }
  if (peer.buf) { heap_caps_free(peer.buf); peer.buf=nullptr; }
}

// Wait on the UDP and TCP sockets together. A voice connection following
// discovery no longer has to wait for an unrelated recvfrom timeout.
bool diagnostic_ready(int udp, unsigned station, unsigned mask, bool listening) {
  if (listener<0 || handoff.load()) return true;
  fd_set fds;
  FD_ZERO(&fds);
  FD_SET(udp,&fds);
  FD_SET(listener,&fds);
  int high=std::max(listener,udp);
#ifdef STACKCHAN_K151_LAN_UPDATE
  if (install_listener>=0) {
    FD_SET(install_listener,&fds);
    high=std::max(high,install_listener);
  }
#endif
  timeval poll{0,200000};
  if (select(high+1,&fds,nullptr,nullptr,&poll) <= 0) return false;
  const bool diagnostic = FD_ISSET(udp,&fds);
  int server=listener;
  active=&peer;
#ifdef STACKCHAN_K151_LAN_UPDATE
  if (install_listener>=0 && FD_ISSET(install_listener,&fds)) {
    server=install_listener;
    active=&installer;
  }
#endif
  if (!FD_ISSET(server,&fds)) return diagnostic;
  auto& incoming=*active;
  sockaddr_in from{};
  socklen_t len=sizeof(from);
  incoming.fd=accept(server,reinterpret_cast<sockaddr*>(&from),&len);
  if (incoming.fd < 0) return diagnostic;
  const int immediate=1;
  if (active==&peer)
    (void)setsockopt(incoming.fd,IPPROTO_TCP,TCP_NODELAY,&immediate,sizeof(immediate));
  const timeval timeout{2,0};
  incoming.until=ms()+3000;
  if (from.sin_family==AF_INET && neighbor(ntohl(from.sin_addr.s_addr),station,mask) &&
      setsockopt(incoming.fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout))==0 &&
      setsockopt(incoming.fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout))==0 &&
      psa_generate_random(incoming.aad.data()+4,16)==PSA_SUCCESS &&
      incoming.transfer(incoming.aad.data()+4,16,true)) {
    const size_t n=incoming.receive();
    const auto header=std::span(incoming.buf->plain).first(n);
    bool ok=active==&peer && peer.req.parse(header,std::time(nullptr));
#ifdef STACKCHAN_K151_LAN_UPDATE
    if (active==&installer)
      ok=update::authenticate(proposal,header,installer.aad.data()+4);
#endif
    if (ok && listening) { handoff.store(true); return diagnostic; }
    if (ok) incoming.error(Error::busy);
  }
  incoming.close_client();
  return diagnostic;
}

bool pending() { return handoff.load(); }

void reject() {
  if (!pending()) return;
  active->error(Error::busy);
  active->close_client();
  handoff.store(false);
}

void run(K151LiveConversation& live, PersistentGuard& ledger, const std::function<bool()>& allowed) {
  if (!pending()) return;
  if (active==&peer) {
    const auto result = exchange(live,ledger,allowed);
    if (result!=Error::ok) peer.error(result);
  }
#ifdef STACKCHAN_K151_LAN_UPDATE
  else {
    installer.until=ms()+230000;
    const timeval timeout{8,0};
    update::Pipe pipe{installer.buf->plain.data(),[]{return installer.receive();},
                      [](size_t n){return installer.write(n);}};
    if (!live.wireless_idle() ||
        setsockopt(installer.fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout))!=0 ||
        !update::run(proposal,pipe,allowed)) installer.error(Error::offline);
  }
#endif
  active->close_client();
  handoff.store(false);
}
} // namespace stackchan::standalone::lan::voice
#endif
