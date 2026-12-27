// SPDX-License-Identifier: MIT
// Real stream/session/voice pipeline; fake hardware, neural model, API and sink.
#include "native_wake_controller.hpp"
#include "voice_turn_coordinator.hpp"
#include "guarded_voice_speaker.hpp"
#include "native_voice_loop.hpp"
#include <array>
#include <atomic>
#include <cassert>
#include <functional>
#include <iostream>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>
using namespace stackchan::standalone;
struct Store:AtomicKv {
  std::vector<uint8_t> budget;
  std::function<void()> on_commit;
  ReadValue read(std::string_view k,size_t bound) override {
    if (k!="budget" || budget.empty()) return {ReadCode::missing,{}};
    if (budget.size()>bound) return {ReadCode::failure,{}};
    return {ReadCode::found,budget};
  }
  bool commit(std::string_view k,std::span<const uint8_t> b) override {
    if(k!="budget") { return false; }
    budget.assign(b.begin(),b.end());
    if(on_commit)on_commit();
    return true;
  }
};
struct Hardware {
  bool mic=false,amp=false,fail_close=false;
  int on=0;
  std::function<void()> mic_opening, mic_closing;
  AudioHooks hooks() { return {
    [this]{if(fail_close)return false;if(mic_closing)mic_closing();mic=false;return true;},
    [this]{amp=false;return true;}, []{return true;},
    [this]{++on;if(mic_opening)mic_opening();mic=true;return true;}, []{return true;},
    [this]{amp=true;return true;}, []{return true;}}; }
};
struct Mic:MonoMicReader {
  Hardware& hw; bool question=false,fail=false; int calls=0;
  std::function<void()> hook;
  std::function<int16_t(int)> signal;
  explicit Mic(Hardware& h,bool q=false):hw(h),question(q){}
  bool read_10ms(std::span<int16_t> pcm) override {
    assert(hw.mic && !hw.amp && pcm.size()==240);
    if(hook)hook();
    ++calls; if(fail)return false;
    for(auto& v:pcm)v=signal?signal(calls):question?(calls<=8?2000:0):-7000;
    return true;
  }
};
struct Model:NativeWakePort {
  bool available=true,reset_ok=true;
  NativeWakeFormat fmt{16000,480,1,16};
  NativeWakeResult reply=NativeWakeResult::detected;
  int calls=0,resets=0;
  std::vector<std::vector<int16_t>> frames;
  std::function<void()> hook;
  bool ready() const override {return available;}
  NativeWakeFormat format() const override {return fmt;}
  NativeWakeResult detect(std::span<int16_t> pcm) override {
    ++calls; frames.emplace_back(pcm.begin(),pcm.end());
    if(hook) { hook(); }
    return reply;
  }
  bool reset() override {++resets; return reset_ok;}
};
struct Api:VoiceApiPort {
  Hardware& hw; int calls=0;
  std::function<void(std::span<const int16_t>)> on_question;
  std::function<void(VoiceApiStage)> on_reply;
  explicit Api(Hardware& h):hw(h){}
  VoiceApiReply request(const VoiceApiRequest& r) override {
    assert(!hw.mic && !hw.amp);
    assert(r.dispatch_permit && r.dispatch_permit->consume_once(r.stage,r.session_epoch));
    VoiceApiReply v; v.success=true;v.http_status=200;v.finished_ms=r.started_ms+1;
    if(calls==0){
      assert(r.stage==VoiceApiStage::transcribe);
      if(on_question)on_question(r.pcm24k);
      for(auto sample:r.pcm24k)assert(sample==0 || sample==2000);
      v.utf8_text="질문";
    }
    else if(calls==1){assert(r.stage==VoiceApiStage::respond);v.utf8_text="답변";}
    else {assert(calls==2 && r.stage==VoiceApiStage::synthesize);v.pcm24k.assign(240,1);}
    ++calls;
    if(on_reply)on_reply(r.stage);
    return v;
  }
};
struct Sink:VoiceSpeakerPort {
  Hardware& hw; int calls=0;
  std::function<void()> on_play;
  explicit Sink(Hardware& h):hw(h){}
  VoicePlaybackResult play_pcm24k(std::span<const int16_t> pcm,uint64_t now) override {
    assert(!hw.mic && hw.amp && !pcm.empty());++calls;
    if(on_play)on_play();
    return {true,now+1};
  }
};
struct Fixture {
  Store store;PersistentGuard ledger{store};Session session;
  std::atomic_bool stop{false},consent{true},time{true},busy{false};
  Hardware hardware;AudioGuard audio{hardware.hooks()};
  Mic wake_mic{hardware},question_mic{hardware,true};Model model;
  Api api{hardware};Sink sink{hardware};
  GuardedVoiceSpeaker speaker{audio,sink,stop,consent,busy};
  VoiceDialogEntry entry{session,ledger,api,speaker,stop,consent,time,busy};
  MicFrameBridge bridge{question_mic,stop,busy};
  VoiceTurnCoordinator turn{session,ledger,entry,bridge,audio,stop,consent,busy,
                            QuestionCapture::allocate_host_pcm};
  std::optional<NativeWakeController> native;
  VoiceModelConfig models{"stt_test","gpt_test","tts_test","voice_test"};
  Fixture() {
    assert(ledger.provision_budget(true));
    // No personal SWK1 profile is manufactured/saved for this provider.
    session.boot(1000,true,model.ready());
    assert(!session.cloud_enabled());
    assert(audio.initialize(true,true));
    native.emplace(session,entry,wake_mic,audio,model);
  }
  NativeWakeEvent wake() {
    assert(native->begin(1000));
    assert(native->poll(1010).step==NativeWakeStep::listening);
    assert(native->poll(1020).step==NativeWakeStep::listening);
    return native->poll(1030);
  }
};
int main(int argc,char** argv) {
  assert(argc==2);const std::string_view test=argv[1];
  Fixture x;
  if (test.starts_with("limit_")) {
    auto ledger = BudgetLedger::fresh();
    constexpr uint64_t now = 1800000000;
    if (test == "limit_storage_fault") {
      assert(!ledger.reserve(now, true, [](auto){return false;}));
      assert(!ledger.wait_seconds(now + 86400).has_value());
      return 0;
    }
    const bool day = test == "limit_day";
    const unsigned count = day ? 100 : 30, interval = day ? 600 : 30;
    const uint64_t next = now + (day ? 86400 : 3600);
    for (unsigned i=0; i<count; ++i)
      assert(ledger.reserve(now + interval*i, true, [](auto){return true;}));
    const auto saved = ledger.serialize();
    auto restored = BudgetLedger::restore(saved);
    assert(restored && restored->wait_seconds(now + (count-1)*interval) == (day ? 27000 : 2730));
    assert(restored->wait_seconds(next-1) == 1 && restored->wait_seconds(next) == 0);
    assert(!restored->reserve(next-1, true, [](auto){assert(false);return true;}));
    assert(restored->serialize() == saved);
    assert(restored->reserve(next, true, [](auto){return true;}));
    return 0;
  }
  if (test.starts_with("loop_limit_")) {
    constexpr uint64_t t = 1800000000;
    for (auto at : {t, t + 20}) {
      assert(x.ledger.reserve(at, true, true));
      x.ledger.cancel_permit();
    }
    const auto previous = x.store.budget;
    x.session.cloud_enable(true);
    NativeVoiceLoop loop{x.session,x.ledger,*x.native,x.turn,x.audio,x.model,
                         x.stop,x.consent,x.busy,[]{return true;}};
    auto poll = [&](uint64_t ms, uint64_t sec){return loop.poll(ms,t+sec,x.models);};
    assert(poll(1000, 59) != NativeVoiceStep::stopped);
    assert(!x.hardware.mic && !x.hardware.amp && !x.turn.active() && !x.native->active());
    assert(x.store.budget == previous && !x.ledger.permit_active() && !x.api.calls);
    if (test != "loop_limit_resume") {
      if (test == "loop_limit_stop") x.stop = true;
      assert(poll(1010, test == "loop_limit_stop" ? 60 : 58) == NativeVoiceStep::stopped);
      assert(poll(2000, 60) == NativeVoiceStep::stopped && x.store.budget == previous);
      return 0;
    }
    assert(poll(2000, 60) == NativeVoiceStep::listening && x.hardware.mic);
    assert(!x.api.calls && x.store.budget == previous);
    // Only a fresh wake and a new question can charge the next turn.
    assert(poll(2010, 60) == NativeVoiceStep::listening);
    assert(poll(2020, 60) == NativeVoiceStep::questioning);
    x.question_mic.signal = [](int read) -> int16_t {
      const int frame = (read - 1) / 2;
      return frame >= 25 && frame < 29 ? 2000 : 0;
    };
    for (int i = 1; i < 54; ++i)
      assert(poll(2020 + i*20, 60) == NativeVoiceStep::questioning);
    assert(poll(3100, 61) == NativeVoiceStep::answered);
    assert(x.api.calls == 3 && x.sink.calls == 1 && x.ledger.reserved_conversations() == 3);
    return 0;
  }
  if (test.starts_with("loop_network_")) {
    x.session.cloud_enable(true);
    x.model.reply = NativeWakeResult::none;
    bool online = true;
    int due = 0, rung = 0;
    NativeVoiceLoop loop{x.session, x.ledger, *x.native, x.turn, x.audio, x.model,
                         x.stop, x.consent, x.busy, [&] { return online; }};
    NativeVoiceLoop::Extras extras;
    if (test != "loop_network_strict") extras.network_down = [&] { return !online; };
    extras.alarm_due = [&](uint64_t) { return std::exchange(due, 0) == 1; };
    extras.play_alarm = [&](uint64_t) { assert(!x.hardware.mic); ++rung; return true; };
    assert(loop.configure(std::move(extras)));
    const auto poll = [&](uint64_t ms) { return loop.poll(ms, 1800000000 + ms / 1000, x.models); };
    assert(poll(1000) == NativeVoiceStep::listening && x.hardware.mic);
    if (test == "loop_network_during_listening") {
      // The link falls while the microphone or the model is busy.
      x.model.hook = [&] { online = false; };
      assert(poll(1010) == NativeVoiceStep::listening);
      assert(poll(1020) == NativeVoiceStep::waiting_network && !x.hardware.mic);
      x.model.hook = {};
    } else {
      online = false;
    }
    if (test == "loop_network_strict") {
      assert(poll(1010) == NativeVoiceStep::stopped && !x.hardware.mic);
      return 0;
    }
    // Twenty minutes without a network: nothing listens and nothing is lost.
    for (uint64_t ms = 1040; ms < 1'200'000; ms += 100'000)
      assert(poll(ms) == NativeVoiceStep::waiting_network && !x.hardware.mic && !x.audio.stopped());
    due = 1;
    assert(poll(1'200'000) == NativeVoiceStep::alarm && rung == 1);
    assert(poll(1'200'010) == NativeVoiceStep::waiting_network && rung == 1);
    if (test == "loop_network_stop") {
      x.stop = true;
      assert(poll(1'200'020) == NativeVoiceStep::stopped && x.audio.stopped());
      online = true;
      assert(poll(1'200'030) == NativeVoiceStep::stopped);
      return 0;
    }
    online = true;
    assert(poll(1'200'020) == NativeVoiceStep::listening && x.hardware.mic);
    x.model.reply = NativeWakeResult::detected;
    NativeVoiceStep step{};
    for (uint64_t ms = 1'200'030; ms < 1'200'100 && step != NativeVoiceStep::questioning; ms += 10)
      step = poll(ms);
    assert(step == NativeVoiceStep::questioning && !x.native->faulted());
    // A question in progress still ends with the link.
    online = false;
    assert(poll(1'200'110) == NativeVoiceStep::stopped);
    return 0;
  }
  if (test == "loop_stop_once") {
    NativeVoiceLoop loop{x.session, x.ledger, *x.native, x.turn, x.audio, x.model,
                         x.stop, x.consent, x.busy, [] { return true; }};
    assert(loop.poll(1000, 1800000000, x.models) == NativeVoiceStep::listening);
    x.stop = true;
    assert(loop.poll(1010, 1800000000, x.models) == NativeVoiceStep::stopped);
    assert(!x.hardware.mic && !x.hardware.amp && x.audio.stopped());
    assert(x.session.state() == State::stopped && !x.ledger.permit_active());
    // Explicit owner teardown follows the fault returned by poll(). It must
    // not run codec callbacks again after their resources have been released.
    int late_closes = 0;
    x.hardware.mic_closing = [&] { ++late_closes; };
    const auto stopped_epoch = x.session.epoch();
    assert(loop.cancel() == NativeVoiceStep::stopped);
    assert(late_closes == 0 && x.session.epoch() == stopped_epoch);
    return 0;
  }
  constexpr int initial_quiet=QuestionCapture::kInitialQuietFrames;
  if(test=="loop_wake_tail" || test.starts_with("loop_silent_question")) {
    const bool new_question=test=="loop_wake_tail";
    const bool stop_on_close=test=="loop_silent_question_stop";
    const bool fail_close=test=="loop_silent_question_close_fault";
    constexpr int quiet=initial_quiet;
    constexpr int endpoint=QuestionCapture::kEndFrames;
    // An initial wake tail, an almost sufficient quiet run, then one more
    // transient. The question begins only after a full new quiet run.
    constexpr int question_at=4+quiet-1+1+quiet;
    x.question_mic.signal=[=](int read) -> int16_t {
      const int frame=(read-1)/2;
      if(new_question && (frame<4 || frame==4+quiet-1))return 7000;
      return new_question && frame>=question_at && frame<question_at+4?2000:0;
    };
    x.api.on_question=[](std::span<const int16_t> pcm) {
      assert(pcm.size()==4*QuestionCapture::kFrame);
      for(const auto sample:pcm)assert(sample==2000);
    };
    x.session.cloud_enable(true);
    NativeVoiceLoop loop{x.session,x.ledger,*x.native,x.turn,x.audio,x.model,
                         x.stop,x.consent,x.busy,[]{return true;}};
    const auto poll=[&](uint64_t now){return loop.poll(now,1800000000,x.models);};
    assert(poll(1000)==NativeVoiceStep::listening);
    assert(poll(1010)==NativeVoiceStep::listening);
    assert(poll(1020)==NativeVoiceStep::questioning);
    const auto epoch=x.session.epoch();
    const auto budget=x.store.budget;
    if(new_question) {
      for(int frame=0;frame<question_at;++frame) {
        assert(poll(1040+uint64_t(frame)*20)==NativeVoiceStep::questioning);
        assert(x.session.state()==State::ready && !x.turn.has_question_audio());
        assert(x.api.calls==0 && x.store.budget==budget);
      }
      for(int frame=question_at;frame<question_at+4+endpoint-1;++frame)
        assert(poll(1040+uint64_t(frame)*20)==NativeVoiceStep::questioning);
      assert(poll(1040+uint64_t(question_at+4+endpoint-1)*20)==NativeVoiceStep::answered);
      assert(x.api.calls==3 && x.sink.calls==1 && x.ledger.reserved_conversations()==1);
    } else {
      for(uint64_t now=1040;now<6020;now+=20)
        assert(poll(now)==NativeVoiceStep::questioning);
      const auto reads=x.question_mic.calls;
      if(stop_on_close)x.hardware.mic_closing=[&]{x.stop=true;};
      if(fail_close)x.hardware.fail_close=true;
      const auto result=poll(6020);
      assert(x.question_mic.calls==reads);
      assert(x.api.calls==0 && x.sink.calls==0 && x.store.budget==budget);
      assert(!x.turn.active() && !x.turn.has_question_audio());
      assert(!x.ledger.reserve(1800000000,true,true,epoch));
      if(stop_on_close || fail_close) {
        assert(result==NativeVoiceStep::stopped && x.session.state()==State::stopped);
        assert(poll(6520)==NativeVoiceStep::stopped);
        if(fail_close)assert(x.audio.state()==AudioState::fault);
      } else {
        assert(result==NativeVoiceStep::cooldown && x.session.state()==State::cooldown);
        assert(!x.hardware.mic && !x.hardware.amp && x.audio.state()==AudioState::idle);
        assert(poll(6519)==NativeVoiceStep::cooldown);
        assert(poll(6520)==NativeVoiceStep::listening);
        assert(poll(6530)==NativeVoiceStep::listening);
        assert(poll(6540)==NativeVoiceStep::questioning && x.session.epoch()>epoch);
      }
    }
    std::cout<<"PASS "<<test<<'\n';return 0;
  }
  if(test.starts_with("loop_")) {
    x.question_mic.signal=[](int read) -> int16_t {
      const int frame=(read-1)/2;
      return frame>=initial_quiet && frame<initial_quiet+4?2000:0;
    };
  }
  if(test=="loop_interrupted" || test=="loop_speaks_first") {
    x.session.cloud_enable(true);
    x.turn.recover_cloud_failures(true);
    bool over=test=="loop_interrupted";
    int due=over?0:1, first=0;
    std::vector<bool> meant, opened;
    NativeVoiceLoop loop{x.session,x.ledger,*x.native,x.turn,x.audio,x.model,
                         x.stop,x.consent,x.busy,[]{return true;}};
    NativeVoiceLoop::Extras extras;
    extras.follow_up_wanted=[]{return true;};
    extras.question_opened=[&](bool follow){
      // On a cut the new guarded stream must already be collecting audio
      // while the connection for this follow-up is prepared.
      assert(!x.hardware.amp);
      if(follow && over) assert(x.hardware.mic && x.turn.active());
      opened.push_back(follow);
    };
    extras.first_due=[&](uint64_t,uint64_t){return std::exchange(due,0)==1;};
    extras.speak_first=[&](uint64_t,uint64_t){assert(!x.hardware.mic);++first;return true;};
    extras.talked_over=[&]{return over;};
    extras.went_on=[&](bool spoke){meant.push_back(spoke);};
    assert(loop.configure(std::move(extras)));
    uint64_t now=1000;
    const auto poll=[&]{const auto r=loop.poll(now,1800000000+now/10,x.models);now+=20;assert(r!=NativeVoiceStep::stopped);return r;};
    const auto until=[&](NativeVoiceStep wanted){const auto from=now;while(poll()!=wanted)assert(now-from<20000);return now-from;};
    if(test=="loop_speaks_first") {
      x.model.reply=NativeWakeResult::none;
      due=0;
      assert(poll()==NativeVoiceStep::listening && x.hardware.mic);
      due=1;
      assert(poll()==NativeVoiceStep::answered && first==1);
      // The microphone opens for the reply without a wake word. Nobody has to reply.
      assert(poll()==NativeVoiceStep::questioning && opened==std::vector<bool>{true});
      x.question_mic.signal=[](int)->int16_t{return 0;};
      const auto waited=until(NativeVoiceStep::cooldown);
      assert(waited>=7900 && waited<=8300 && meant.empty());
      until(NativeVoiceStep::listening);
      assert(x.api.calls==0 && first==1);
      std::cout<<"PASS "<<test<<'\n';return 0;
    }
    x.question_mic.signal=[](int read)->int16_t{const int frame=(read-1)/2;return frame>=25 && frame<29?2000:0;};
    until(NativeVoiceStep::answered);
    assert(meant.empty());
    x.model.reply=NativeWakeResult::none;
    // The words that go on are heard at once: no pause and no quiet before them.
    x.question_mic.calls=0;
    x.question_mic.signal=[](int read)->int16_t{return read<=40?2000:0;};
    x.api.calls=0;
    std::size_t heard=0;
    x.api.on_question=[&](std::span<const int16_t> pcm){heard=pcm.size();};
    const auto quick=until(NativeVoiceStep::questioning);
    assert(quick<=60 && !x.turn.awaiting_quiet());
    until(NativeVoiceStep::answered);
    // A confirmed interruption keeps 40 ms more of the new recording.
    static_assert(QuestionCapture::kInterruptSettleFrames == 3);
    assert(heard==(40-2*QuestionCapture::kInterruptSettleFrames+2*QuestionCapture::kKeptEndFrames)*240);
    assert(meant==std::vector<bool>{true});
    // Nothing more was said after the second one, which makes the next one harder.
    x.question_mic.signal=[](int)->int16_t{return 0;};
    until(NativeVoiceStep::questioning);
    over=false;
    until(NativeVoiceStep::cooldown);
    assert(meant==(std::vector<bool>{true,false}));
    until(NativeVoiceStep::listening);
    assert(opened==(std::vector<bool>{false,true,true}) && meant.size()==2);
    std::cout<<"PASS "<<test<<'\n';return 0;
  }
  if(test.starts_with("loop_link_lost_during_")) {
    // The same moments as below, but only the Wi-Fi link is gone: the owner loop
    // drops at most this question and listens again when the link is back.
    const auto when=test.substr(std::string_view("loop_link_lost_during_").size());
    bool online=true;
    const auto lose=[&]{online=false;};
    NativeVoiceLoop loop{x.session,x.ledger,*x.native,x.turn,x.audio,x.model,
                         x.stop,x.consent,x.busy,[&]{return online;}};
    NativeVoiceLoop::Extras extras;
    extras.network_down=[&]{return !online;};
    assert(loop.configure(std::move(extras)));
    x.entry.tolerate_lost_link([&]{return !online;});
    x.turn.recover_cloud_failures(true);
    x.session.cloud_enable(true);
    uint64_t now=1000;
    const auto poll=[&](uint64_t step){const auto r=loop.poll(now,1800000000+now/1000,x.models);now+=step;return r;};
    if(when=="wake_open")x.hardware.mic_opening=lose;
    if(when=="wake_read")x.wake_mic.hook=lose;
    if(when=="detect")x.model.hook=lose;
    if(when=="reservation")x.store.on_commit=[&,first=true]()mutable{if(std::exchange(first,false))lose();};
    if(when=="stt")x.api.on_reply=[&](VoiceApiStage stage){if(stage==VoiceApiStage::transcribe)lose();};
    if(when=="tts")x.api.on_reply=[&](VoiceApiStage stage){if(stage==VoiceApiStage::synthesize)lose();};
    if(when=="playback")x.sink.on_play=lose;
    bool failed=false,answered=false,waited=false;
    int listened=0;
    for(int i=0;i<4000 && !(waited && listened>1);++i) {
      const auto step=poll(x.turn.active()?20:10);
      assert(step!=NativeVoiceStep::stopped);
      if(step==NativeVoiceStep::questioning && x.turn.active()) {
        if(when=="question_open")x.hardware.mic_opening=nullptr;
        if(when=="question_read")x.question_mic.hook=lose;
        if(when=="question_close")x.hardware.mic_closing=lose;
      }
      if(when=="question_open" && step==NativeVoiceStep::listening)x.hardware.mic_opening=lose;
      failed|=step==NativeVoiceStep::turn_failed;
      answered|=step==NativeVoiceStep::answered;
      if(step==NativeVoiceStep::waiting_network && !std::exchange(waited,true)) {
        assert(!x.hardware.mic && !x.hardware.amp && !x.ledger.permit_active());
        x.hardware.mic_opening=x.hardware.mic_closing=nullptr;
        x.wake_mic.hook=x.model.hook=x.question_mic.hook=nullptr;
        x.model.reply=NativeWakeResult::none;
        now+=200'000;
        assert(poll(10)==NativeVoiceStep::waiting_network);
        online=true;
      }
      if(waited && step==NativeVoiceStep::listening)++listened;
    }
    assert(waited && listened==2 && x.hardware.mic && !x.audio.stopped());
    const bool spoken=when=="tts" || when=="playback", asked=!when.starts_with("wake_");
    assert(answered==spoken && failed==(asked && !spoken));
    assert(x.ledger.reserved_conversations()==(when=="reservation" || when=="stt" || spoken?1u:0u));
    assert(x.api.calls==(spoken?3:when=="stt"?1:0) && x.sink.calls==(spoken?1:0));
    // STOP ends it at any time.
    x.stop=true;
    assert(poll(10)==NativeVoiceStep::stopped);
    std::cout<<"PASS "<<test<<'\n';return 0;
  }
  if(test.starts_with("loop_lost_during_")) {
    bool measured_ready=true;
    auto revoke=[&]{measured_ready=false;};
    NativeVoiceLoop loop{x.session,x.ledger,*x.native,x.turn,x.audio,x.model,
                         x.stop,x.consent,x.busy,[&]{return measured_ready;}};
    const auto budget_before=x.store.budget;
    x.session.cloud_enable(true);
    const auto poll=[&](uint64_t now){return loop.poll(now,1800000000,x.models);};
    uint64_t loss_poll=1000;
    int api_calls=0, speaker_calls=0;
    bool reserved=false;
    if(test=="loop_lost_during_wake_open") {
      x.hardware.mic_opening=revoke;
    } else if(test=="loop_lost_during_wake_read") {
      x.wake_mic.hook=revoke;
    } else {
      assert(poll(1000)==NativeVoiceStep::listening);
      assert(poll(1010)==NativeVoiceStep::listening);
      loss_poll=1020;
      if(test=="loop_lost_during_detect") {
        x.model.hook=revoke;
      } else if(test=="loop_lost_during_question_open") {
        x.hardware.mic_opening=revoke;
      } else {
        assert(poll(1020)==NativeVoiceStep::questioning);
        loss_poll=1040;
        if(test=="loop_lost_during_question_read") {
          x.question_mic.hook=revoke;
        } else {
          for(int frame=0;frame<initial_quiet+28;++frame,loss_poll+=20)
            assert(poll(loss_poll)==NativeVoiceStep::questioning);
          if(test=="loop_lost_during_question_close") {
            x.hardware.mic_closing=revoke;
          } else {
            reserved=true;
            if(test=="loop_lost_during_reservation") {
              x.store.on_commit=revoke;
            } else if(test=="loop_lost_during_playback") {
              x.sink.on_play=revoke;
              api_calls=3;
              speaker_calls=1;
            } else {
              const bool during_stt=test=="loop_lost_during_stt";
              assert(during_stt || test=="loop_lost_during_tts");
              const auto target=during_stt?VoiceApiStage::transcribe:VoiceApiStage::synthesize;
              x.api.on_reply=[&,target](VoiceApiStage stage){if(stage==target)revoke();};
              api_calls=during_stt?1:3;
            }
          }
        }
      }
    }
    const auto result=poll(loss_poll);
    assert(!measured_ready);
    assert(x.api.calls==api_calls && x.sink.calls==speaker_calls);
    assert(result==NativeVoiceStep::stopped);
    assert(x.session.state()==State::stopped && x.audio.stopped());
    assert(!x.hardware.mic && !x.hardware.amp && !x.native->active());
    assert(!x.turn.active() && !x.turn.has_question_audio());
    assert(!x.ledger.permit_active());
    assert(x.ledger.reserved_conversations()==(reserved?1u:0u));
    assert((x.store.budget!=budget_before)==reserved);
    if(test=="loop_lost_during_wake_open")assert(x.wake_mic.calls==0);
    if(test=="loop_lost_during_detect")assert(x.hardware.on==1);
    measured_ready=true;
    assert(poll(loss_poll+20)==NativeVoiceStep::stopped);
    std::cout<<"PASS "<<test<<'\n';return 0;
  }
  if(test.starts_with("loop_")) {
    bool measured_ready=true;
    NativeVoiceLoop loop{x.session,x.ledger,*x.native,x.turn,x.audio,x.model,
                         x.stop,x.consent,x.busy,[&]{return measured_ready;}};
    if(test=="loop_no_memory")measured_ready=false;
    if(test=="loop_no_model")x.model.available=false;
    if(test=="loop_no_memory" || test=="loop_no_model") {
      assert(loop.poll(1000,1800000000,x.models)==NativeVoiceStep::stopped);
      assert(x.wake_mic.calls==0 && x.hardware.on==0 && x.api.calls==0);
      measured_ready=true;x.model.available=true;
      assert(loop.poll(1010,1800000000,x.models)==NativeVoiceStep::stopped);
    } else {
      if(test!="loop_cloud_off")x.session.cloud_enable(true);
      assert(loop.poll(1000,1800000000,x.models)==NativeVoiceStep::listening);
      if(test=="loop_stop" || test=="loop_revoke" || test=="loop_memory_lost") {
        if(test=="loop_stop")x.stop=true;
        if(test=="loop_revoke")x.consent=false;
        if(test=="loop_memory_lost")measured_ready=false;
        assert(loop.poll(1010,1800000000,x.models)==NativeVoiceStep::stopped);
        assert(!x.hardware.mic && x.api.calls==0);
      } else {
        assert(loop.poll(1010,1800000000,x.models)==NativeVoiceStep::listening);
        assert(loop.poll(1020,1800000000,x.models)==NativeVoiceStep::questioning);
        assert(!x.native->active() && x.turn.active());
        NativeVoiceStep result{};
        constexpr uint64_t end=1040+(initial_quiet+28)*20;
        for(uint64_t now=1040;now<=end;now+=20)result=loop.poll(now,1800000000,x.models);
        if(test=="loop_cloud_off") {
          assert(result==NativeVoiceStep::stopped && x.api.calls==0);
        } else {
          assert(result==NativeVoiceStep::answered && x.api.calls==3 && x.sink.calls==1);
          assert(loop.poll(end+100,1800000000,x.models)==NativeVoiceStep::cooldown);
          assert(!x.hardware.mic && !x.hardware.amp);
          assert(loop.poll(end+600,1800000000,x.models)==NativeVoiceStep::listening);
          assert(x.hardware.mic && !x.hardware.amp && !x.turn.active());
        }
      }
    }
    assert(!x.ledger.has_profile());
    std::cout<<"PASS "<<test<<'\n';return 0;
  }
  if(test=="turn" || test=="cloud_off") {
    if(test=="turn")x.session.cloud_enable(true); // Fake requests only.
    const auto event=x.wake();
    assert(event.step==NativeWakeStep::detected && event.epoch);
    assert(x.session.state()==State::ready && x.audio.state()==AudioState::idle);
    assert(!x.hardware.mic && !x.native->active());
    assert(x.turn.arm(*event.epoch,1040));
    VoiceTurnStep result=VoiceTurnStep::inactive;
    for(int i=0;i<=28;++i)result=x.turn.poll(1060+uint64_t(i)*20,1800000000,x.models);
    if(test=="turn") {
      assert(result==VoiceTurnStep::answered && x.api.calls==3 && x.sink.calls==1);
      assert(!x.hardware.mic && !x.hardware.amp && !x.busy.load());
      assert(x.session.state()==State::cooldown && x.ledger.reserved_conversations()==1);
      assert(!x.native->begin(1700));
      assert(x.native->begin(2200));
      (void)x.native->poll(2210);(void)x.native->poll(2220);
      auto next=x.native->poll(2230);
      assert(next.step==NativeWakeStep::detected && next.epoch && *next.epoch>*event.epoch);
      assert(x.api.calls==3);
    } else assert(result==VoiceTurnStep::aborted && x.api.calls==0);
  } else if(test=="guard_stop" || test=="guard_consent" || test=="guard_speaker") {
    if(test=="guard_stop")x.stop=true;
    if(test=="guard_consent")x.consent=false;
    if(test=="guard_speaker")x.busy=true;
    assert(!x.native->begin(1000));
    assert(x.wake_mic.calls==0 && x.hardware.on==0 && x.model.calls==0);
  } else if(test=="missing_model") {
    x.model.available=false;assert(!x.native->begin(1000));
    assert(x.hardware.on==0 && x.model.calls==0);
  } else if(test=="bad_format") {
    for(int i=0;i<6;++i) {
      Fixture a;
      if(i==0)a.model.fmt.sample_rate_hz=24000;
      if(i==1)a.model.fmt.channels=2;
      if(i==2)a.model.fmt.bits_per_sample=32;
      if(i==3)a.model.fmt.chunk_samples=0;
      if(i==4)a.model.fmt.chunk_samples=159;
      if(i==5)a.model.fmt.chunk_samples=2049;
      assert(!a.native->begin(1000));
      assert(a.native->faulted() && a.hardware.on==0 && a.model.calls==0);
    }
  } else if(test=="chunking") {
    x.model.fmt.chunk_samples=512;x.model.reply=NativeWakeResult::none;
    assert(x.native->begin(1000));
    for(int i=1;i<=10;++i)assert(x.native->poll(1000+i*10).step==NativeWakeStep::listening);
    assert(x.model.calls==3 && x.wake_mic.calls==10);
    for(const auto& frame:x.model.frames)assert(frame.size()==512);
    assert(x.native->cancel().step==NativeWakeStep::rejected);
    assert(!x.hardware.mic && x.native->faulted() && !x.native->begin(1200));
  } else if(test=="large_chunk") {
    x.model.fmt.chunk_samples=2048;x.model.reply=NativeWakeResult::none;
    assert(x.native->begin(1000));
    for(int i=1;i<=30;++i)assert(x.native->poll(1000+i*10).step==NativeWakeStep::listening);
    assert(x.model.calls==2 && x.model.frames[0].size()==2048);
  } else if(test=="late_read_stop" || test=="late_read_consent" || test=="late_read_speaker") {
    assert(x.native->begin(1000));
    x.wake_mic.hook=[&]{
      if(test=="late_read_stop")x.stop=true;
      if(test=="late_read_consent")x.consent=false;
      if(test=="late_read_speaker")x.busy=true;
    };
    assert(x.native->poll(1010).step==NativeWakeStep::rejected);
    assert(x.wake_mic.calls==1 && x.model.calls==0 && !x.hardware.mic);
  } else if(test=="late_detect_stop" || test=="late_detect_consent" || test=="late_detect_speaker") {
    x.model.hook=[&]{
      if(test=="late_detect_stop")x.stop=true;
      if(test=="late_detect_consent")x.consent=false;
      if(test=="late_detect_speaker")x.busy=true;
    };
    auto e=x.wake();assert(e.step==NativeWakeStep::rejected && !e.epoch);
    assert(x.session.state()==State::stopped && x.api.calls==0 && !x.hardware.mic);
  } else if(test=="io_failure") {
    assert(x.native->begin(1000));x.wake_mic.fail=true;
    assert(x.native->poll(1010).step==NativeWakeStep::rejected);
    assert(x.model.calls==0 && !x.hardware.mic && x.native->faulted());
  } else if(test=="model_error" || test=="unknown_model_result") {
    x.model.reply=test=="model_error"?NativeWakeResult::error:static_cast<NativeWakeResult>(77);
    auto e=x.wake();assert(e.step==NativeWakeStep::rejected && !e.epoch);
    assert(x.native->faulted() && x.api.calls==0 && !x.hardware.mic);
  } else if(test=="close_failure") {
    x.model.hook=[&]{x.hardware.fail_close=true;};
    auto e=x.wake();assert(e.step==NativeWakeStep::rejected && !e.epoch);
    assert(x.audio.state()==AudioState::fault && x.api.calls==0);
  } else if(test=="reset_failure") {
    x.model.hook=[&]{x.model.reset_ok=false;};
    auto e=x.wake();assert(e.step==NativeWakeStep::rejected && !e.epoch);
    assert(x.api.calls==0 && !x.hardware.mic);
  } else if(test=="format_change") {
    x.model.hook=[&]{x.model.fmt.chunk_samples=512;};
    auto e=x.wake();assert(e.step==NativeWakeStep::rejected && !e.epoch && x.api.calls==0);
  } else if(test=="gap" || test=="clock_rollback") {
    assert(x.native->begin(1000));
    if(test=="gap") {
      // The robot needed over 100 ms between its first two polls, because the
      // first interval holds the model reset, microphone start and screen.
      EndTrace::clear();
      assert(x.native->poll(1000).step==NativeWakeStep::listening);
      assert(x.native->poll(1000+NativeWakeController::kMaxOpeningGapMs).step==NativeWakeStep::listening);
      const auto reads=x.wake_mic.calls;
      assert(x.native->poll(3501).step==NativeWakeStep::rejected && x.native->faulted());
      const auto trace=EndTrace::read();
      assert(x.wake_mic.calls==reads && trace[1] && trace[6]==501 && !trace[2]);
      return 0;
    }
    auto e=x.native->poll(999);
    assert(e.step==NativeWakeStep::rejected && !e.epoch);
    assert(x.wake_mic.calls==0 && x.model.calls==0 && x.native->faulted());
  } else if(test=="resume_between_polls" || test=="resume_in_read" ||
            test=="resume_in_detect" || test=="first_read_format") {
    assert(x.native->begin(1000));
    if(test=="first_read_format") {
      x.wake_mic.hook=[&]{x.model.fmt.channels=2;};
      assert(x.native->poll(1010).step==NativeWakeStep::rejected);
      assert(x.model.calls==0);
    } else {
      assert(x.native->poll(1010).step==NativeWakeStep::listening);
      assert(x.native->poll(1020).step==NativeWakeStep::listening);
      auto resume=[&]{x.session.stop();assert(x.session.resume(1030));};
      if(test=="resume_between_polls")resume();
      if(test=="resume_in_read")x.wake_mic.hook=resume;
      if(test=="resume_in_detect")x.model.hook=resume;
      const auto e=x.native->poll(1030);
      assert(e.step==NativeWakeStep::rejected && !e.epoch);
      assert(x.model.calls==(test=="resume_in_detect"?1:0));
    }
    assert(!x.hardware.mic && x.native->faulted() && x.api.calls==0);
    assert(x.session.state()==State::stopped);
  } else if(test=="inactive_lifetime") {
    auto e=x.wake();assert(e.epoch);
    assert(x.native->cancel().step==NativeWakeStep::inactive);
    x.native.reset();
    assert(x.session.state()==State::ready && x.turn.arm(*e.epoch,1040));
  } else if(test=="active_destruction") {
    assert(x.native->begin(1000));x.native.reset();
    assert(!x.hardware.mic && x.audio.stopped() && x.api.calls==0);
  } else assert(false);
  std::cout<<"native-wake fake-model case PASS; no device/API\n";
}
