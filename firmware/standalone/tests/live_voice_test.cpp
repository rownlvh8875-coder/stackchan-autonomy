// SPDX-License-Identifier: MIT
// Speech-to-speech conversation with a scripted service on a second thread. No network or device.
#include "live_voice.hpp"
#include "lan_voice.hpp"
#include "question_capture.hpp"

#undef NDEBUG
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <map>
#include <string>
#include <thread>

using namespace stackchan::standalone;
using namespace std::chrono_literals;

namespace {
constexpr uint64_t kUnix = 1798087080;

struct Kv final : AtomicKv {
  std::map<std::string, std::vector<uint8_t>, std::less<>> data;
  int commits = 0;
  ReadValue read(std::string_view key, size_t) override {
    const auto it = data.find(key);
    return it == data.end() ? ReadValue{ReadCode::missing, {}} : ReadValue{ReadCode::found, it->second};
  }
  bool commit(std::string_view key, std::span<const uint8_t> bytes) override {
    ++commits;
    data[std::string(key)].assign(bytes.begin(), bytes.end());
    return true;
  }
};

// The decoder's own tests cover JSON. Here a message is a list of short words.
struct WordDecoder final : LiveDecoder {
  bool decode(std::span<const uint8_t> raw, LiveMessage& out, std::vector<int16_t>& pcm) override {
    out = {};
    std::string text(raw.begin(), raw.end());
    for (std::size_t at = 0; at < text.size();) {
      const auto end = std::min(text.find('|', at), text.size());
      const auto word = text.substr(at, end - at);
      at = end + 1;
      const auto value = word.substr(std::min(word.size(), word.find(':') + 1));
      if (word == "ready") out.setup_complete = true;
      else if (word == "done") out.turn_complete = true;
      else if (word == "bye") out.going_away = true;
      else if (word == "voice") out.voice = true;
      else if (word == "session") continue;
      else if (word.starts_with("heard:")) out.heard = value;
      else if (word.starts_with("said:")) out.said = value;
      else if (word.starts_with("pcm:")) pcm.resize(std::stoul(value), 1000);
      else if (word.starts_with("rest:")) pcm.resize(pcm.size() + std::stoul(value), 0);
      else if (word.starts_with("timer:")) out.calls.push_back({"c1", "set_timer", "", std::stod(value), 0, 0});
      else if (word.starts_with("note:")) out.calls.push_back({"c2", "remember", value, 0, 0, 0});
      else if (word == "weather") out.calls.push_back({"c3", "get_weather", "서울", 0, 37.57, 126.98});
      else if (word == "cancel") out.cancelled.push_back("c5");
      else if (word == "anotherlook") out.calls.push_back({"c6", "look", "", 0, 0, 0});
      else if (word == "look") out.calls.push_back({"c5", "look", "", 0, 0, 0});
      else if (word == "end") out.calls.push_back({"c4", "end_conversation", "", 0, 0, 0});
      else return false;
    }
    return true;
  }
};

struct ScriptedLink final : LiveLink {
  std::mutex mutex;
  std::deque<std::string> incoming;
  std::vector<std::string> sent;
  bool ack_start = false;
  bool can_open = true, connected = false, broken = false;
  int opens = 0, closes = 0;
  std::chrono::milliseconds slow_open{0};
  std::function<void()> on_close;
  std::function<void(ScriptedLink&, std::string_view)> on_send; // Called with the lock held.

  bool open() override {
    std::this_thread::sleep_for(slow_open);
    const std::lock_guard<std::mutex> lock(mutex);
    ++opens;
    broken = false;
    return connected = can_open;
  }
  bool send(std::string_view text) override {
    const std::lock_guard<std::mutex> lock(mutex);
    if (!connected || broken) return false;
    sent.emplace_back(text);
    if (text.starts_with("{\"setup\"")) incoming.push_back("ready");
    if (ack_start && text == livewire::kActivityStart) incoming.push_back("session");
    if (on_send) on_send(*this, text);
    return true;
  }
  Read read(std::vector<uint8_t>& message, unsigned wait_ms) override {
    for (unsigned waited = 0;; ++waited) {
      {
        const std::lock_guard<std::mutex> lock(mutex);
        if (!connected || broken) return Read::lost;
        if (!incoming.empty()) {
          message.assign(incoming.front().begin(), incoming.front().end());
          incoming.pop_front();
          return Read::message;
        }
      }
      if (waited >= wait_ms) return Read::nothing;
      std::this_thread::sleep_for(1ms);
    }
  }
  void close() override {
    if (on_close) on_close();
    const std::lock_guard<std::mutex> lock(mutex);
    if (connected) ++closes;
    connected = false;
    incoming.clear();
  }
  int count(std::string_view part) {
    const std::lock_guard<std::mutex> lock(mutex);
    return static_cast<int>(std::ranges::count_if(sent, [&](const auto& s) { return s.find(part) != s.npos; }));
  }
};

struct Speaker final : VoiceSpeakerPort {
  std::function<uint64_t()> now;
  std::size_t sound = 0, gaps = 0, plays = 0;
  bool finish_ok = true;
  std::function<void(std::size_t)> on_block;
  VoicePlaybackResult play_pcm24k(std::span<const int16_t>, uint64_t) override { return {}; }
  VoicePlaybackResult play_source24k(PcmSource& source, uint64_t started) override {
    ++plays;
    std::atomic_bool stop{false}, consent{true};
    const auto finished = stream_pcm_source_guarded(source, started, stop, consent,
        [&](std::span<const int16_t> block) {
          assert(block.size() == 240);
          (block[0] ? sound : gaps) += block.size();
          if (on_block) on_block(sound);
          std::this_thread::sleep_for(100us); // A hundred times faster than the loudspeaker.
          return true;
        }, [&]() -> std::optional<uint64_t> { return now(); });
    return finished && finish_ok ? VoicePlaybackResult{true, *finished} : VoicePlaybackResult{};
  }
};

struct Robot {
  std::atomic_bool stop{false}, consent{true}, time{true}, lost{false};
  Kv kv;
  Session session;
  PersistentGuard ledger{kv};
  GptAgent agent;
  ScriptedLink link;
  WordDecoder decoder;
  LiveTalk talk{link, decoder, [](const LiveCall& call) -> std::optional<std::string> {
    if (call.name != "get_weather") return std::nullopt;
    return "맑음 3도";
  }};
  Speaker speaker;
  std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
  // Turn taking uses audio time. Other scenarios run at 10x real time.
  uint64_t audio_time = 0;
  uint64_t now() const {
    if (audio_time) return audio_time;
    return 1000 + static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - began).count() / 100);
  }
  LiveVoice voice{session, ledger, talk, agent, speaker, stop, consent, time,
                  {[this] { return now(); }, [this] {
                     if (audio_time) audio_time += 2;
                     std::this_thread::sleep_for(200us);
                   }, [this] { return lost.load(); },
                   [this](uint64_t) { connect(); }, [this] { faces.push_back(agent.face()); },
                   [this] { ++looks; return picture; }, [] { return kUnix; }, [this](float v) { voice_level = v; },
                   [this] { return talked_over; }}};
  int looks = 0;
  bool talked_over = false;
  float voice_level = 0;
  std::vector<uint8_t> picture{0xff, 0xd8, 0xff};
  std::vector<RobotFace> faces;
  std::atomic_bool quit{false};
  std::thread network{[this] {
    while (!quit.load())
      if (!talk.work()) std::this_thread::sleep_for(1ms);
  }};
  uint64_t unix_now = kUnix;

  Robot() {
    speaker.now = [this] { return now(); };
    assert(ledger.restore_budget_for_setup(true) && ledger.use_live_limits());
    assert(talk.prepare());
    agent.attach(kv);
    session.boot(now(), true, true);
    session.cloud_enable(true);
  }
  ~Robot() {
    quit = true;
    network.join();
  }
  void connect() {
    if (talk.usable()) return;
    auto setup = agent.live_setup("gemini-4-live", "Puck", now(), unix_now);
    assert(setup);
    talk.open(std::move(*setup));
  }
  uint64_t start() {
    while (session.state() != State::wake_wait) {
      if (audio_time) audio_time += 10;
      session.tick(now());
      std::this_thread::sleep_for(1ms);
    }
    const auto epoch = session.wake(now());
    assert(epoch && ledger.admit_builtin_wake(*epoch, true, true));
    connect();
    assert(session.speech_started(now(), *epoch));
    unix_now += 61;
    return *epoch;
  }
  bool ask(std::size_t seconds = 2, bool going_on = false) {
    const auto epoch = start();
    if (!voice.question_started(epoch, unix_now, going_on)) return false;
    std::vector<int16_t> speech(seconds * 24000, 500);
    for (std::size_t at = 480; at <= speech.size(); at += 480) voice.hear(std::span(speech).first(at));
    return voice.answer(epoch, now(), speech, [] { return true; });
  }
};

void answer_with(Robot& r, std::vector<std::string> messages) {
  r.link.on_send = [messages](ScriptedLink& link, std::string_view text) {
    if (text == livewire::kActivityEnd)
      link.incoming.insert(link.incoming.end(), messages.begin(), messages.end());
  };
}

void plain_answer() {
  Robot r;
  answer_with(r, {"heard:호주의 수도는?", "said:캔버라예요.|pcm:12000", "pcm:24000", "done"});
  assert(r.ask());
  assert(r.speaker.plays == 1 && r.speaker.sound == 36000 && r.session.state() == State::cooldown);
  // The whole question left as sound between its two marks, once.
  assert(r.link.count("activityStart") == 1 && r.link.count("activityEnd") == 1 && r.link.count("audio/pcm;rate=16000") == 20);
  assert(r.agent.conversation_open() && r.agent.turns() == 1 && !r.ledger.permit_active());
  assert(r.ledger.live_questions() == 1);
  // The next question uses the same connection.
  answer_with(r, {"heard:인구는?", "said:약 47만 명이에요.|pcm:9000|done"});
  assert(r.ask() && r.link.opens == 1 && r.speaker.sound == 45120 && r.agent.turns() == 2);
  // Later the conversation goes on in a new connection that is told about it.
  r.talk.close();
  while (r.talk.phase() != LiveTalk::Phase::closed) std::this_thread::sleep_for(1ms);
  assert(r.link.closes == 1);
  r.connect();
  while (r.talk.phase() != LiveTalk::Phase::open) std::this_thread::sleep_for(1ms);
  assert(r.link.opens == 2 && r.link.count("캔버라예요") == 1);
}

void question_before_connection() {
  Robot r;
  r.link.slow_open = 60ms; // The owner has finished speaking by then.
  answer_with(r, {"heard:몇 시야?|said:세 시예요.|pcm:7000|done"});
  assert(r.ask() && r.speaker.sound == 7200 && r.link.count("audio/pcm;rate=16000") == 20);
  const std::lock_guard<std::mutex> lock(r.link.mutex);
  assert(r.link.sent[0].starts_with("{\"setup\"") && r.link.sent[1] == livewire::kActivityStart &&
         r.link.sent.back() == livewire::kActivityEnd);
}

void functions() {
  Robot r;
  r.link.on_send = [](ScriptedLink& link, std::string_view text) {
    if (text == livewire::kActivityEnd) {
      link.incoming.push_back("heard:십 초 타이머 맞춰 줘|timer:10");
      link.incoming.push_back("done"); // This turn only asked for the function.
    }
    if (text.find("\"c1\"") != text.npos) {
      assert(text.find("10초 타이머") != text.npos);
      link.incoming.push_back("said:맞췄어요.|pcm:12000|done");
    }
  };
  assert(r.ask() && r.speaker.sound == 12000 && r.agent.timer_due(r.now() + 11000));
  // The look-up is answered beside the owner task.
  r.link.on_send = [](ScriptedLink& link, std::string_view text) {
    if (text == livewire::kActivityEnd) link.incoming.push_back("heard:날씨|weather|done");
    if (text.find("맑음 3도") != text.npos) link.incoming.push_back("said:맑아요.|pcm:12000|done");
  };
  assert(r.ask() && r.speaker.sound == 24000);
  // The robot never writes a secret down by itself.
  r.link.on_send = [](ScriptedLink& link, std::string_view text) {
    if (text == livewire::kActivityEnd) link.incoming.push_back("heard:번호 바꿨어|note:현관 비밀번호는 별표|done");
    if (text.find("\"c2\"") != text.npos) {
      assert(text.find("하지 못했음") != text.npos);
      link.incoming.push_back("said:네.|pcm:12000|done");
    }
  };
  assert(r.ask() && r.agent.notes().empty());
  r.link.on_send = [](ScriptedLink& link, std::string_view text) {
    if (text == livewire::kActivityEnd) link.incoming.push_back("heard:커피 좋아하는 거 기억해 줘|note:커피를 좋아함|done");
    if (text.find("\"c2\"") != text.npos) link.incoming.push_back("said:기억했어요.|pcm:12000|done");
  };
  assert(r.ask() && r.agent.notes().size() == 1);
  answer_with(r, {"heard:그만하자|said:안녕히 계세요.|pcm:12000", "end", "done", "done"});
  assert(r.ask() && !r.agent.conversation_open() && r.agent.turns() == 0);
}

void gaps_and_long_answers() {
  Robot r;
  // The rest arrives late: silence first, then the rest.
  answer_with(r, {"heard:이야기|said:옛날에|pcm:7200"});
  bool late = false;
  r.speaker.on_block = [&](std::size_t sound) {
    if (r.speaker.gaps == 0 || std::exchange(late, true)) return;
    assert(sound == 7200);
    const std::lock_guard<std::mutex> lock(r.link.mutex);
    r.link.incoming.push_back("pcm:12000|done");
  };
  assert(r.ask() && r.speaker.sound == 19200 && r.speaker.gaps > 0);
  // A weak link: sound trickles in. Each pause is longer than the last one, so there are few.
  int pieces = 0, pauses = 0;
  std::size_t gaps = r.speaker.gaps;
  bool quiet = false;
  r.speaker.on_block = [&](std::size_t) {
    if (std::exchange(quiet, r.speaker.gaps != std::exchange(gaps, r.speaker.gaps)) != quiet && quiet) ++pauses;
    const std::lock_guard<std::mutex> lock(r.link.mutex);
    // Script at least one second of starvation in audio blocks, not
    // host thread scheduling time. Exercise the actual slow-link threshold.
    if (r.speaker.gaps >= 24000 && quiet && r.link.incoming.empty() && pieces < 24) r.link.incoming.push_back(++pieces == 24 ? "pcm:2400|done" : "pcm:2400");
  };
  r.speaker.sound = r.speaker.gaps = gaps = 0;
  answer_with(r, {"heard:이야기|said:옛날에|pcm:7200"});
  assert(r.ask() && r.speaker.sound == 7200 + 24 * 2400 && pauses <= 3);
  // It now knows that the link is slow and waits between two phrases, not within one.
  assert(r.voice.slow_answer());
  pieces = 0;
  std::size_t waits = 0, before = r.speaker.sound = 0;
  r.speaker.on_block = [&](std::size_t sound) {
    const bool gap = sound == std::exchange(before, sound);
    if (gap) assert(sound % 12000 == 0);
    waits += gap;
    const std::lock_guard<std::mutex> lock(r.link.mutex);
    if (gap && r.link.incoming.empty() && pieces < 6) r.link.incoming.push_back(++pieces == 6 ? "pcm:12000|rest:2400|done" : "pcm:12000|rest:2400");
  };
  answer_with(r, {"heard:이야기|said:옛날에|pcm:12000|rest:2400"});
  assert(r.ask() && r.speaker.sound == 7 * 12000 && waits > 0);
  r.speaker.on_block = {};
  r.speaker.sound = 0;
  // A long answer without any wait ends that.
  answer_with(r, {"heard:이야기|said:옛날에|pcm:72000|done"});
  assert(r.ask() && r.speaker.sound == 72000 && !r.voice.slow_answer());
  // Too long: cut at the limit, and the rest never reaches the next answer.
  r.speaker.sound = 0;
  std::vector<std::string> endless{"heard:길게", "said:끝없는 이야기"};
  endless.insert(endless.end(), 40, "pcm:16000");
  endless.push_back("done");
  answer_with(r, endless);
  const auto opens = r.link.opens;
  assert(r.ask() && r.speaker.sound <= LiveVoice::kMaxSpokenSamples + 240 && r.speaker.sound > 18 * 24000);
  const auto stats = r.voice.take_result();
  assert(stats && stats->end == LiveEnd::truncated && stats->played <= 19000);
  answer_with(r, {"heard:짧게|said:네.|pcm:7200|done"});
  r.speaker.sound = 0;
  assert(r.ask() && r.speaker.sound == 7200 && r.link.opens == opens + 1);
  assert(r.link.count("재생 미완료") == 1 && r.link.count("끝없는 이야기") == 0);
}

void failures() {
  {
    Robot r; // No connection at all.
    r.link.can_open = false;
    assert(!r.ask() && r.session.cloud_failed() && !r.ledger.permit_active() && r.link.opens == 2);
    assert(r.session.recover_cloud_failure(r.now()));
    r.link.can_open = true;
    answer_with(r, {"heard:다시|said:네.|pcm:7200|done"});
    assert(r.ask() && r.speaker.plays == 1);
  }
  {
    Robot r; // The connection breaks while waiting.
    r.link.on_send = [](ScriptedLink& link, std::string_view text) {
      if (text == livewire::kActivityEnd) link.broken = true;
    };
    assert(!r.ask() && r.session.cloud_failed() && r.speaker.plays == 0 && !r.agent.conversation_open());
  }
  {
    Robot r; // It breaks while the answer is playing: what arrived is spoken.
    r.link.on_send = [](ScriptedLink& link, std::string_view text) {
      if (text == livewire::kActivityEnd) link.incoming = {"heard:음|said:그건|pcm:12000", "damaged"};
    };
    assert(r.ask() && r.speaker.sound == 12000 && r.session.state() == State::cooldown);
  }
  {
    Robot r; // The service never answers, not even the second time.
    assert(!r.ask() && r.session.cloud_failed() && !r.talk.usable());
    assert(r.link.opens == 2 && r.link.count("activityEnd") == 2 && r.ledger.live_questions() == 1);
  }
  {
    Robot r; // It ignores the first question. The robot asks again by itself.
    bool ignored = false;
    r.link.on_send = [&](ScriptedLink& link, std::string_view text) {
      if (text == livewire::kActivityEnd && std::exchange(ignored, true))
        link.incoming.push_back("heard:몇 시야?|said:세 시예요.|pcm:12000|done");
    };
    assert(r.ask() && r.speaker.sound == 12000 && r.link.opens == 2 && r.ledger.live_questions() == 1);
    assert(r.link.count("audio/pcm;rate=16000") == 40 && r.agent.turns() == 1);
  }
  {
    Robot r; // A connection that takes nine seconds is used, not started again.
    r.link.slow_open = 900ms;
    answer_with(r, {"heard:몇 시야?|said:세 시예요.|pcm:12000|done"});
    assert(r.ask() && r.link.opens == 1 && r.speaker.sound == 12000);
  }
  {
    Robot r; // The end of an old attempt does not fail the question for the next one.
    r.link.slow_open = 50ms;
    r.link.can_open = false;
    const auto epoch = r.start();
    while (r.talk.phase() != LiveTalk::Phase::opening) std::this_thread::sleep_for(1ms);
    r.talk.close();
    r.connect();
    assert(r.voice.question_started(epoch, r.unix_now));
    while (r.link.opens < 1) std::this_thread::sleep_for(1ms);
    r.link.can_open = true;
    answer_with(r, {"heard:몇 시야?|said:세 시예요.|pcm:12000|done"});
    const std::vector<int16_t> speech(24000, 500);
    r.voice.hear(speech);
    assert(r.voice.answer(epoch, r.now(), speech, [] { return true; }) && r.link.opens == 2);
  }
  {
    Robot r; // Wi-Fi was already gone: nothing is charged.
    r.lost = true;
    assert(!r.ask() && r.session.cloud_failed() && r.ledger.live_questions() == 0);
  }
  {
    Robot r; // STOP while waiting.
    r.link.on_send = [&](ScriptedLink&, std::string_view text) {
      if (text == livewire::kActivityEnd) r.stop = true;
    };
    assert(!r.ask() && r.session.state() == State::stopped && r.speaker.plays == 0);
  }
  {
    Robot r; // Silence is an answer to words not meant for the robot.
    answer_with(r, {"heard:여보 밥 먹자", "done"});
    assert(r.ask() && r.speaker.plays == 0 && r.session.state() == State::cooldown && !r.agent.conversation_open());
  }
}

// The real segmenter on scripted sound, 20 ms at a time. Loud and quiet lengths
// alternate. Returns the pause in ms that ended the question.
struct Heard {
  std::size_t pause_ms = 0;
  bool answered = false;
  // The words travel in real time while the sound runs faster.
  bool about(std::size_t ms) const { return pause_ms >= ms && pause_ms < ms + 200; }
};
Heard converse(Robot& r, std::initializer_list<int> lengths_ms, bool immediate_correction = true) {
  r.link.ack_start = true; // Normal service, not the dead connection test.
  // Match VoiceTurnCoordinator::use_live for both recording deadlines.
  r.audio_time = r.now();
  r.speaker.on_block = [&](std::size_t) { r.audio_time += 10; };
  r.session.allow_stories(true);
  const auto epoch = r.start();
  QuestionCapture capture;
  capture.allow_stories(true);
  capture.answer_long_questions(true);
  std::vector<int16_t> frame(QuestionCapture::kFrame);
  bool loud = true, started = false;
  bool expect_words = false;
  std::string received;
  const auto step = [&] {
    std::ranges::fill(frame, static_cast<int16_t>(loud ? 1000 : 3));
    const auto event = capture.push(frame, false, false);
    if (event == CaptureResult::speech_started && !std::exchange(started, true))
      assert(r.voice.question_started(epoch, r.unix_now));
    r.voice.hear(capture.recorded());
    if (event == CaptureResult::speech_started) {
      if (capture.voice_run() >= LiveVoice::kGoesOnFrames) expect_words = true;
      const auto pause = r.voice.pause(capture.pause_frames(), capture.voice_run());
      capture.end_after(pause.frames, pause.words);
      // This script models an immediate transcript. A busy build host may
      // otherwise consume the entire pause window before scheduling the
      // network thread. Delayed and missing responses have separate tests.
      // A resumed question keeps the old transcript. Wait for new words
      // once per real speech segment, never for a click inside a pause.
      if ((received.empty() || immediate_correction) && expect_words && capture.pause_frames() == LiveVoice::kAskPause) {
        const auto deadline = std::chrono::steady_clock::now() + 1s;
        while (r.talk.heard() == received) {
          assert(std::chrono::steady_clock::now() < deadline);
          std::this_thread::sleep_for(1ms);
        }
        received = r.talk.heard();
        expect_words = false;
      }
    }
    r.audio_time += 20;
    std::this_thread::sleep_for(1ms);
    return event == CaptureResult::ready;
  };
  for (const int length : lengths_ms) {
    for (int ms = 0; ms < length; ms += 20)
      if (step()) goto ready;
    loud = !loud;
  }
  loud = false;
  while (!step()) {}
ready:
  const auto pause = capture.pause_frames() * 20;
  return {pause, r.voice.answer(epoch, r.now(), capture.audio(), [] { return true; })};
}

void turn_taking() {
  for (const bool immediate : {true, false}) {
    Robot r; // Give an unfinished correction time to land. No stale answer or extra charge.
    int ends = 0;
    r.link.on_send = [&](ScriptedLink& link, std::string_view text) {
      if (text != livewire::kActivityEnd) return;
      if (++ends == 1) link.incoming = {"heard:아니 서울 말고|said:서울|pcm:7200|done"};
      else {
        // Make the old text visible for a few scheduled audio frames.
        std::this_thread::sleep_for(18ms);
        link.incoming = {"heard:부산 날씨는 어때|said:부산은 맑아요.|pcm:12000|done"};
      }
    };
    const auto result = converse(r, {1000, 1160, 800}, immediate);
    assert(result.answered && ends == 2 && r.talk.said() == "부산은 맑아요.");
    if (immediate) assert(result.about(600));
    else assert(result.pause_ms >= 600 && result.pause_ms <= 1400);
    assert(r.speaker.sound == 12000 && r.link.count("activityStart") == 2 && r.ledger.live_questions() == 1);
  }
  {
    Robot r; // A finished question is answered after a short pause, others wait longer.
    answer_with(r, {"heard:수도가 어디야?", "said:서울이에요.|pcm:12000|done"});
    auto result = converse(r, {1000});
    assert(result.answered && result.about(600) && r.speaker.sound == 12000);
    answer_with(r, {"heard:오늘 회의했어.", "said:그랬군요.|pcm:12000|done"});
    assert((result = converse(r, {1000})).answered && result.about(1000));
    answer_with(r, {"heard:회의를 했는데", "said:네.|pcm:12000|done"});
    assert((result = converse(r, {1000})).answered && result.about(1400));
    // One short word is enough.
    answer_with(r, {"heard:응.", "said:좋아요.|pcm:12000|done"});
    assert((result = converse(r, {120})).answered && result.about(1000));
    assert(r.link.count("activityStart") == 4 && r.link.count("activityEnd") == 4 && r.ledger.live_questions() == 4);
  }
  {
    Robot r; // Going on after a pause takes the first answer back, with its functions.
    int ends = 0;
    r.link.on_send = [&](ScriptedLink& link, std::string_view text) {
      if (text == livewire::kActivityEnd && ++ends == 1)
        link.incoming = {"heard:십 초 타이머 맞춰 주는데|timer:10", "done"};
      else if (text == livewire::kActivityEnd)
        link.incoming = {"heard:아니 이십 초|timer:20", "done"};
      if (text.find("\"c1\"") != text.npos) link.incoming.push_back("said:맞췄어요.|pcm:12000|done");
    };
    const auto result = converse(r, {1000, 1000, 600});
    assert(result.answered && ends == 2 && r.speaker.sound == 12000 && r.link.count("toolResponse") == 1);
    assert(r.link.count("지금부터 20초 타이머") == 1);
    assert(!r.agent.timer_due(r.now() + 15000) && r.agent.timer_due(r.now() + 21000));
    assert(r.link.count("activityStart") == 2 && r.ledger.live_questions() == 1);
    // Both parts are one question for the conversation.
    r.talk.close();
    while (r.talk.phase() != LiveTalk::Phase::closed) std::this_thread::sleep_for(1ms);
    r.connect();
    while (r.talk.phase() != LiveTalk::Phase::open) std::this_thread::sleep_for(1ms);
    assert(r.link.count("주는데 아니 이십 초") == 1);
  }
  {
    Robot r; // The end of the old answer comes late and must not reach the new one.
    int ends = 0;
    r.link.on_send = [&](ScriptedLink& link, std::string_view text) {
      if (text != livewire::kActivityEnd) return;
      if (++ends == 1) link.incoming = {"heard:내일은|said:내일은 맑|pcm:24000"};
      else link.incoming = {"said:아요.|pcm:24000", "done", "heard:뭐 하지?|said:산책해요.|pcm:12000", "done"};
    };
    assert(converse(r, {1000, 1000, 600}).answered && r.speaker.sound == 12000 && r.talk.said() == "산책해요.");
  }
  {
    Robot r; // A click in the pause changes nothing.
    answer_with(r, {"heard:몇 시야?|said:세 시예요.|pcm:12000|done"});
    const auto result = converse(r, {1000, 540, 20});
    assert(result.answered && r.link.count("activityEnd") == 1 && r.link.count("activityStart") == 1);
  }
}

void faces() {
  Robot r;
  answer_with(r, {"heard:오늘 힘들었어|said:고생 많았어요.|pcm:12000"});
  bool more = false;
  r.speaker.on_block = [&](std::size_t sound) {
    if (sound < 6000 || std::exchange(more, true)) return;
    const std::lock_guard<std::mutex> lock(r.link.mutex);
    r.link.incoming.push_back("said: 그래도 끝나서 다행이에요.|pcm:12000|done");
  };
  assert(r.ask() && r.faces == (std::vector{RobotFace::sad, RobotFace::happy}) && r.agent.face() == RobotFace::neutral);
}

void looking() {
  {
    Robot r;
    answer_with(r, {"heard:봐 줘|look", "cancel", "done", "said:취소|pcm:7200|done"});
    assert(r.ask() && !r.looks && !r.link.count("inlineData"));
  }
  for (auto words : {"카메라 켜지 마", "사진 찍지 말아 줘", "오늘은 월요일이지?", "사진 찍으면 안 돼", "이거 봐 주지 마",
                     "오늘 기분이 어때?", "내일 무슨 요일이야?", "부산 날씨는 어때?", "오늘 한 번 알아봐 줘",
                     "카메라 안 쓰고 이거 뭐야?", "사진 찍어도 돼?", "사진 찍어 줘 취소", "사진 필요 없어. 지금 뭐가 보여?"}) {
    Robot r;
    r.link.on_send = [&](ScriptedLink& link, std::string_view text) {
      if (text == livewire::kActivityEnd) link.incoming = {std::string("heard:") + words + "|look", "done"};
      if (text.find("c5") != text.npos && text.find("toolResponse") != text.npos)
        link.incoming.push_back("said:네.|pcm:7200|done");
    };
    assert(r.ask() && !r.looks && !r.link.count("inlineData"));
  }
  {
    Robot r;
    r.link.on_send = [](ScriptedLink& link, std::string_view text) {
      if (text == livewire::kActivityEnd) link.incoming = {"look|look", "heard:이거 뭐야?|anotherlook", "done"};
      if (text.find("inlineData") != text.npos) link.incoming.push_back("said:공|pcm:7200|done");
    };
    assert(r.ask() && r.looks == 1 && r.link.count("inlineData") == 1);
  }
  {
    Robot r; // One picture, only for words that ask for it, and only before the answer.
    r.link.on_send = [](ScriptedLink& link, std::string_view text) {
      if (text == livewire::kActivityEnd) link.incoming = {"heard:사진 한 장 찍어 줘|look", "done"};
      if (text.find("\"c5\"") != text.npos) link.incoming.push_back("said:빨간 컵이에요.|pcm:12000|done");
    };
    assert(r.ask() && r.looks == 1 && r.speaker.sound == 12000);
    assert(r.link.count(R"("parts":[{"inlineData":{"mimeType":"image/jpeg","data":"/9j/"}}])") == 1);
    r.picture.clear(); // The camera failed.
    assert(r.ask() && r.looks == 2 && r.link.count("inlineData") == 1 && r.link.count("아무것도 찍히지 않았음") == 1);
  }
  {
    Robot r;
    r.link.on_send = [](ScriptedLink& link, std::string_view text) {
      if (text == livewire::kActivityEnd) link.incoming = {"heard:오늘 회의가 많았어|look", "done"};
      if (text.find("\"c5\"") != text.npos) link.incoming.push_back("said:힘들었겠네요.|pcm:12000|done");
    };
    assert(r.ask() && r.looks == 0 && r.link.count("inlineData") == 0);
  }
  {
    Robot r; // Not while the loudspeaker runs.
    r.link.on_send = [](ScriptedLink& link, std::string_view text) {
      if (text == livewire::kActivityEnd) link.incoming = {"heard:이거 뭐야?|said:어디 봐요.|pcm:12000"};
      if (text.find("\"c5\"") != text.npos) link.incoming.push_back("said:지금은 못 봐요.|pcm:7200|done");
    };
    bool called = false;
    r.speaker.on_block = [&](std::size_t sound) {
      if (sound < 4800 || std::exchange(called, true)) return;
      const std::lock_guard<std::mutex> lock(r.link.mutex);
      r.link.incoming.insert(r.link.incoming.end(), {"look", "done"});
    };
    assert(r.ask() && r.looks == 0 && r.speaker.sound == 19200);
  }
}

void only_noise() {
  Robot r; // The service says nothing about a question without a voice. Neither does the robot.
  r.link.on_send = [](ScriptedLink& link, std::string_view text) {
    if (text == livewire::kActivityStart) link.incoming.push_back("session");
  };
  const auto from = r.now();
  assert(r.ask(1) && r.speaker.plays == 0 && r.link.opens == 1 && !r.agent.conversation_open());
  assert(r.now() - from >= 5000 && r.now() - from < 14000);
  // With a voice in it, the same question is asked once more on a new connection.
  r.link.on_send = [&](ScriptedLink& link, std::string_view text) {
    if (text == livewire::kActivityStart) link.incoming.push_back(link.opens == 2 ? "voice" : "session");
    if (text == livewire::kActivityEnd && link.opens == 3) link.incoming.push_back("heard:몇 시야?|said:세 시요.|pcm:12000|done");
  };
  assert(r.ask() && r.link.opens == 3 && r.speaker.sound == 12000);
  // So is one that was long enough for words but that the service heard no voice in.
  r.link.on_send = [&](ScriptedLink& link, std::string_view text) {
    if (text == livewire::kActivityStart) link.incoming.push_back("session");
    if (text == livewire::kActivityEnd && link.opens == 4) link.incoming.push_back("heard:몇 시야?|said:세 시요.|pcm:12000|done");
  };
  assert(r.ask() && r.link.opens == 4 && r.speaker.sound == 24000);
  // But only once.
  const auto plays = r.speaker.plays;
  r.link.on_send = [](ScriptedLink& link, std::string_view text) {
    if (text == livewire::kActivityStart) link.incoming.push_back("session");
  };
  assert(r.ask() && r.link.opens == 5 && r.speaker.plays == plays);
  // A noise that does not end is not followed for 15 seconds.
  Robot fan;
  fan.link.on_send = r.link.on_send = [](ScriptedLink& link, std::string_view text) {
    if (text == livewire::kActivityStart) link.incoming.push_back("session");
  };
  const auto epoch = fan.start();
  assert(fan.voice.question_started(epoch, fan.unix_now));
  while (!fan.talk.messages()) std::this_thread::sleep_for(1ms);
  fan.talk.prefer_small(true); // The voice may still be on its way.
  assert(!fan.voice.hears_only_noise(9 * 24000));
  fan.talk.prefer_small(false);
  assert(!fan.voice.hears_only_noise(4 * 24000) && fan.voice.hears_only_noise(5 * 24000));
}

void one_use_lead() {
  static uint64_t now = 1000;
  static std::array<int16_t, InterruptionLead::kSamples> ram;
  const auto empty = [] { return std::ranges::all_of(ram, [](int16_t v) { return !v; }); };
  InterruptionLead lead;
  assert(lead.prepare([](size_t n) noexcept -> QuestionCapture::Buffer {
    assert(n == ram.size());
    return {ram.data(), [](int16_t*) {}};
  }, [] { return now; }));
  const auto push = [&](int value, bool voiced = true) {
    now += 10;
    lead.append(voiced, [&](size_t, float& overlap) { overlap = 1; return float(value); });
  };
  const auto refuse = [&](uint64_t epoch) {
    assert(!lead.consume(epoch, [](size_t) { assert(false); }, [](auto) { assert(false); return false; }));
    assert(empty());
  };
  push(1); // Unarmed, including remote trials.
  assert(empty());
  lead.begin();
  push(1);
  refuse(12); // Not sealed by guarded playback.
  lead.begin();
  push(1);
  lead.seal(12);
  refuse(13); // Cannot jump a question.
  lead.begin();
  push(1);
  lead.seal(12);
  now += 1200;
  lead.expire();
  assert(empty());
  lead.begin();
  push(1);
  lead.discontinuity();
  assert(empty());
  push(1, false);
  lead.seal(12);
  refuse(12);
  // The first weak syllable predates the first clear vowel by 300 ms.
  // Do not include an older, unrelated sound or lose the onset.
  lead.begin();
  for (int b = 1; b <= 80; ++b) push(b, b == 60);
  lead.seal(12);
  bool heard_first = false;
  assert(lead.consume(12, [](size_t) {}, [&](auto block) {
    assert(block.back() > 4 * 20);
    heard_first |= block.back() == 4 * 30;
    return true;
  }) && heard_first && empty());
  lead.begin();
  push(1);
  for (int b = 0; b < 25; ++b) push(1, false);
  lead.seal(12);
  refuse(12);
  lead.begin();
  for (int b = 1; b <= 150; ++b) push(b);
  lead.seal(12);
  now += 180;
  int expected = 51;
  assert(lead.consume(12, [](size_t ms) { assert(ms == 1000); }, [&](auto samples) {
    assert(samples.size() == 240 && samples.back() == 4 * expected++);
    return true;
  }) == 1000);
  assert(expected == 151 && empty());
  refuse(12);

  // An actual playback cut in the scripted conversation. No prefix
  // packets during playback, and exactly two additional 100 ms packets
  // before fresh speech in the next question.
  const auto before = OverTrace::lead_count.load();
  Robot r;
  r.voice.attach(lead);
  answer_with(r, {"heard:이야기|said:옛날에|pcm:48000"});
  r.speaker.on_block = [&](size_t sound) {
    assert(lead.active());
    if (sound > 19200) push(750);
    r.talked_over = sound >= 24000;
  };
  assert(r.ask() && r.voice.interrupted() && !empty());
  assert(r.link.count("audio/pcm;rate=16000") == 20 && OverTrace::lead_count.load() == before);
  r.talked_over = false;
  r.speaker.on_block = nullptr;
  r.session.go_on();
  answer_with(r, {"heard:일본의 수도는|said:도쿄|pcm:12000|done"});
  assert(r.ask(2, true) && empty());
  assert(r.link.count("audio/pcm;rate=16000") == 42);
  std::array<int16_t, 1600> prefix{};
  prefix.fill(3000);
  std::string marker;
  livewire::audio_message(marker, prefix);
  assert(r.link.count(marker) == 1 && OverTrace::lead_count.load() == before + 1);
  assert(OverTrace::lead_ms.load() == 200 && r.ledger.live_questions() == 2);
  assert(r.ask() && r.link.count(marker) == 1);
  Robot failure;
  failure.voice.attach(lead);
  answer_with(failure, {"heard:질문|said:답|pcm:24000|done"});
  failure.speaker.on_block = [&](size_t sound) {
    push(22);
    failure.talked_over = sound >= 12000;
  };
  failure.speaker.finish_ok = false;
  assert(!failure.ask() && empty() && !lead.active());
  assert(OverTrace::lead_count.load() == before + 1);
}

void interrupted() {
  one_use_lead();
  Robot r;
  answer_with(r, {"heard:옛날이야기 해 줘|said:옛날 옛적에 산골 마을에 나무꾼이 살았어요.|pcm:96000"}); // More would follow.
  r.speaker.on_block = [&](std::size_t sound) { r.talked_over = sound >= 48000; };
  assert(r.ask() && r.speaker.sound == 48000 && r.agent.conversation_open() && std::abs(r.voice_level - 500) < 1);
  assert(r.voice.interrupted());
  const auto stats = r.voice.take_result();
  assert(stats && stats->end == LiveEnd::interrupted && stats->played == 2000 && !r.voice.take_result());
  r.talked_over = false;
  r.speaker.on_block = nullptr;
  answer_with(r, {"heard:아니 날씨|said:맑아요.|pcm:12000|done"});
  assert(r.ask() && r.speaker.sound == 60000 && r.link.opens == 2); // The old answer is gone.
  assert(!r.voice.interrupted());
  assert(r.link.count("옛날 옛적에 산골 마") == 1 && r.link.count("나무꾼이") == 0);
  assert(r.link.count("여기서 말이 끊겼다") == 1 && r.link.count("네 말을 끊고") == 1);
  // Only the question right after it is about an interruption.
  r.talk.close();
  while (r.talk.phase() != LiveTalk::Phase::closed) std::this_thread::sleep_for(1ms);
  assert(r.ask() && r.link.opens == 3 && r.link.count("네 말을 끊고") == 1);

  // A hit in the last hardware block did not actually interrupt anything.
  Robot last;
  answer_with(last, {"heard:질문|said:답|pcm:12000|done"});
  last.speaker.on_block = [&](std::size_t sound) { last.talked_over = sound >= 12000; };
  assert(last.ask() && last.talked_over && !last.voice.interrupted());
  const auto latest = last.voice.take_result();
  assert(latest && latest->end == LiveEnd::finished);

  // The stream ended early but the playback guard could not attest completion.
  Robot failed;
  answer_with(failed, {"heard:질문|said:답|pcm:24000|done"});
  failed.speaker.on_block = [&](std::size_t sound) { failed.talked_over = sound >= 12000; };
  failed.speaker.finish_ok = false;
  assert(!failed.ask() && failed.speaker.sound == 12000 && !failed.voice.interrupted());
}

void speaking_first() {
  Robot r;
  const auto now = r.now();
  r.link.on_send = [](ScriptedLink& link, std::string_view text) {
    if (text.starts_with("{\"clientContent\"")) link.incoming.push_back("said:수영은 어땠어요?|pcm:12000|done");
    if (text == livewire::kActivityEnd) link.incoming = {"heard:재밌었어|said:다행이에요.|pcm:12000|done"};
  };
  assert(r.voice.speak_first(now, kUnix) && r.speaker.sound == 12000 && r.link.opens == 1);
  assert(r.agent.conversation_open() && r.ledger.live_questions() == 1);
  assert(r.ask() && r.link.opens == 1 && r.speaker.sound == 24000); // The answer uses the same connection.
  // Nothing is said when the service is away, and the robot goes on.
  Robot away;
  away.link.can_open = false;
  assert(!away.voice.speak_first(away.now(), kUnix) && !away.agent.conversation_open() && away.speaker.plays == 0);
  away.link.can_open = true;
  answer_with(away, {"heard:안녕|said:안녕하세요.|pcm:12000|done"});
  assert(away.ask());
  Robot offline;
  offline.lost = true;
  assert(!offline.voice.speak_first(offline.now(), kUnix) && offline.ledger.live_questions() == 0);
}

void long_talk() {
  Kv kv;
  GptAgent agent;
  agent.attach(kv);
  // The longest talk still fits into one setup message.
  std::string words;
  for (int i = 0; i < 250; ++i) words += "\"긴";
  for (unsigned i = 0; i < 15; ++i) agent.live_answered(words, words, 1000 + i);
  assert(agent.turns() == agent::kLiveTurns);
  auto setup = agent.live_setup("gemini-4-live", "Puck", 1014 + 25 * 60'000, kUnix);
  assert(setup && setup->find("25분 전까지 나눈 대화") != setup->npos);
  setup = agent.live_setup("gemini-4-live", "Puck", 1014 + agent::kLiveIdleMs, kUnix);
  assert(setup && setup->find("나눈 대화") == setup->npos && agent.turns() == 0);
}

void live_health() {
  LiveQuality q;
  q.signal(-72);
  assert(q.small() && q.brief());
  q.signal(-71);
  assert(q.small());
  q.signal(-65);
  assert(!q.small());
  LiveResult row{LiveEnd::finished, 66, 0, 16, 2100, 710, 880, 3400, 0};
  q.observe(row);
  assert(q.small() && !q.brief());
  row.upload = 0;
  row.gaps = 1200;
  q.observe(row);
  row.gaps = 0;
  assert(q.brief());
  q.observe(row);
  q.observe(row);
  assert(!q.small() && q.brief());
  q.observe(row);
  assert(!q.brief());
  q.observe({LiveEnd::upload_timeout});
  assert(q.small() && q.brief());
  Kv kv;
  LiveLog log;
  log.load(kv);
  for (int i = 1; i <= 13; ++i) {
    row.reply = i;
    log.append(row);
  }
  assert(kv.commits == 0);
  log.flush(kv);
  log.flush(kv);
  assert(kv.commits == 1 && kv.data["live_log"].size() == LiveLog::max_bytes);
  LiveLog next;
  next.load(kv);
  for (char c : std::string("ignoredK151_LOG_V1?\n")) assert(!next.feed(c));
  unsigned requests = 0;
  for (char c : LiveLog::request) requests += next.feed(c);
  assert(requests == 1);
  char buf[768];
  assert(!next.format(std::span(buf, 4)));
  const std::string_view snapshot(buf, next.format(buf));
  assert(snapshot.starts_with("\nK151_LOG_V1 12 0 1 66 0 16 2100 0 2 3400 0 "));
  assert(snapshot.ends_with(" 13 3400 0\n"));
  kv.data["live_log"][10] ^= 1;
  next.load(kv);
  next.append(row);
  next.flush(kv);
  assert(kv.commits == 1);
  assert(std::string_view(buf, next.format(buf)).starts_with("\nK151_LOG_V1 1 2 "));
}

void limits() {
  live_health();
  Kv kv;
  PersistentGuard ledger(kv);
  assert(!ledger.use_live_limits() && ledger.restore_budget_for_setup(true) && ledger.set_turns_per_minute(6));
  const auto paid = kv.data["budget"];
  assert(ledger.use_live_limits());
  uint64_t now = kUnix, epoch = 0;
  const auto ask = [&](PersistentGuard& guard) {
    ++epoch;
    const bool ok = guard.admit_builtin_wake(epoch, true, true) && guard.reserve(now, true, true, epoch);
    guard.cancel_permit();
    return ok;
  };
  for (int i = 0; i < 15; ++i) assert(ask(ledger));
  assert(!ask(ledger) && ledger.standby_wait_seconds(now) == 60);
  assert(kv.data["budget"] == paid && ledger.reserved_conversations() == 0); // The paid record is untouched.
  PersistentGuard reboot(kv);
  assert(reboot.restore_budget_for_setup(false) && reboot.use_live_limits());
  assert(reboot.standby_wait_seconds(now + 10) == 50 && reboot.standby_wait_seconds(now + 60) == 0);
  int used = 15;
  while (used < 1000) {
    now += 5; // Twelve a minute for more than an hour.
    if (ask(ledger)) ++used;
  }
  now += 60;
  const auto wait = ledger.standby_wait_seconds(now);
  assert(wait && *wait > 22 * 3600 && *wait <= 25 * 3600 && !ask(ledger));
  // A restart keeps the day's count.
  PersistentGuard again(kv);
  assert(again.restore_budget_for_setup(false) && again.use_live_limits() && again.live_questions() == 1000 && !ask(again));
  now += *wait;
  assert(again.standby_wait_seconds(now) == 0 && ask(again) && again.live_questions() < 1000);
  assert(!again.standby_wait_seconds(now - 1)); // The clock went back.
  // Without the free service the old limits stay.
  PersistentGuard paid_only(kv);
  assert(paid_only.restore_budget_for_setup(false) && paid_only.set_turns_per_minute(6));
  for (int i = 0; i < 6; ++i) assert(ask(paid_only));
  assert(!ask(paid_only));
  kv.data["live_usage"][20] ^= 1;
  PersistentGuard damaged(kv);
  assert(damaged.restore_budget_for_setup(false) && !damaged.use_live_limits() && damaged.fatal());
}

// An idle connection that died without a word. The robot notices while the owner speaks.
void dead_connection() {
  {
    // Interleave an owner retry with the slow socket close on the other task.
    ScriptedLink link;
    WordDecoder decoder;
    LiveTalk talk(link, decoder);
    assert(talk.prepare());
    talk.open("{\"setup\":{}}");
    assert(talk.work() && talk.work() && talk.phase()==LiveTalk::Phase::open);
    talk.close();
    link.on_close = [&] {
      assert(!talk.usable());
      talk.open("{\"setup\":{}}");
      talk.begin_question();
      talk.end_question();
    };
    assert(talk.work() && talk.usable());
    assert(talk.work() && talk.work() && talk.phase()==LiveTalk::Phase::open);
    assert(talk.work() && talk.work() && !talk.sending());
    assert(link.opens==2 && link.closes==1 && link.count("activityEnd")==1);
  }
  Robot r;
  bool dead = true;
  r.link.on_send = [&](ScriptedLink& link, std::string_view text) {
    if (link.opens == 1 && dead) return;
    if (text == livewire::kActivityStart) link.incoming.push_back("session");
    if (text == livewire::kActivityEnd) link.incoming.push_back("heard:몇 시야?|said:세 시예요.|pcm:7000|done");
  };
  const auto speak = [&](unsigned pause_ms) {
    const auto epoch = r.start();
    assert(r.voice.question_started(epoch, r.unix_now));
    std::vector<int16_t> speech(3 * 24000, 500);
    for (std::size_t at = 480; at <= speech.size(); at += 480) {
      r.voice.hear(std::span(speech).first(at));
      std::this_thread::sleep_for(std::chrono::microseconds(pause_ms * 100));
    }
    const auto ended = r.now();
    assert(r.voice.answer(epoch, r.now(), speech, [] { return true; }));
    return ended;
  };
  (void)speak(20); // Three seconds of speech.
  // Everything went to the second connection, from the first syllable, and was charged once.
  assert(r.link.opens == 2 && r.link.closes == 1 && r.speaker.sound == 7200 && r.ledger.live_questions() == 1);
  assert(TurnTrace::read()[static_cast<std::size_t>(TurnTrace::Part::request)] == 3);
  {
    const std::lock_guard<std::mutex> lock(r.link.mutex);
    const auto second = std::find_if(r.link.sent.rbegin(), r.link.sent.rend(),
                                     [](const auto& s) { return s.starts_with("{\"setup\""); }).base();
    assert(*second == livewire::kActivityStart && r.link.sent.back() == livewire::kActivityEnd);
    assert(std::count_if(second, r.link.sent.end(), [](const auto& s) { return s.find("audio/pcm") != s.npos; }) == 30);
  }
  // A connection that answers is left alone.
  (void)speak(20);
  assert(r.link.opens == 2 && r.speaker.sound == 14400);
}

void weak_link() {
  Robot r; // From the next connection on, half the data.
  answer_with(r, {"heard:안녕|said:안녕하세요.|pcm:12000|done"});
  assert(r.ask() && r.link.count("rate=16000") > 0 && r.link.count("rate=8000") == 0 && !r.voice.slow_upload());
  r.talk.prefer_small(true);
  assert(r.ask() && r.link.count("rate=8000") == 0);
  r.talk.close();
  while (r.talk.phase() != LiveTalk::Phase::closed) std::this_thread::sleep_for(1ms);
  std::size_t whole = 0, half = 0;
  for (const auto& s : r.link.sent) if (s.find("rate=16000") != s.npos) whole = std::max(whole, s.size());
  assert(r.ask());
  for (const auto& s : r.link.sent) if (s.find("rate=8000") != s.npos) half = std::max(half, s.size());
  assert(half > 1500 && half < whole * 6 / 10);
  Robot late; // A question that was still on its way long after its end.
  late.link.slow_open = 300ms;
  answer_with(late, {"heard:안녕|said:안녕하세요.|pcm:12000|done"});
  assert(late.ask() && late.voice.slow_upload());
}

void wire() {
  // Wireless packets split 10 ms blocks. No prefix of an upload is a
  // question. The whole upload must produce the original wire messages.
  for (size_t length : {size_t{2400}, size_t{19440}, lan::voice::max_question}) {
    std::vector<int16_t> pcm(length);
    for (size_t i = 0; i < length; ++i)
      pcm[i] = static_cast<int16_t>(int((i * 8317) % 65536) - 32768);
    auto staged = pcm;
    lan::voice::QuestionUpload upload(staged);
    for (size_t n = 2048; n < length; n += 2048) {
      assert(upload.advance(n) && upload.ready().empty());
      assert(std::equal(staged.begin() + n, staged.end(), pcm.begin() + n));
    }
    assert(upload.advance(length) && upload.ready().size() == length / 3 * 2);
    auto send = [&](bool buffered) {
      ScriptedLink link;
      WordDecoder decoder;
      LiveTalk talk(link, decoder);
      assert(talk.prepare());
      talk.open("{\"setup\":{}}");
      assert(!talk.submit_buffered(upload.ready()));
      assert(talk.work() && talk.work() && talk.phase() == LiveTalk::Phase::open);
      if (buffered) {
        assert(!talk.submit_buffered({}) && !talk.submit_buffered(upload.ready().first(159)));
        assert(talk.submit_buffered(upload.ready()));
        assert(!talk.submit_buffered(upload.ready()));
      } else {
        talk.begin_question();
        talk.hear(pcm);
        talk.end_question();
      }
      for (unsigned i = 0; i < 100 && talk.sending(); ++i) assert(talk.work());
      assert(!talk.sending() && link.sent.back() == livewire::kActivityEnd);
      return link.sent;
    };
    assert(send(false) == send(true));
  }
  {
    std::array<int16_t, 2400> silence{};
    lan::voice::QuestionUpload upload(silence);
    assert(upload.advance(silence.size()) && upload.ready().empty());
    assert(!upload.advance(silence.size() + 1));
  }
  {
    // One wireless packet may straddle the first and second prompts.
    std::array<int16_t, 4800> pair{};
    pair[2399] = 1000;
    std::fill(pair.begin() + 2400, pair.end(), -125);
    lan::voice::QuestionUpload first(std::span{pair}.first(2400));
    assert(first.advance(2048) && first.ready().empty());
    assert(!first.advance(2047));
    assert(first.advance(2400) && first.ready().size() == 1600);
    assert(std::all_of(pair.begin() + 2400, pair.end(), [](auto s){ return s == -125; }));
  }
  std::string out;
  const int16_t pcm[]{1, -2, 300};
  livewire::audio_message(out, pcm);
  assert(out == R"({"realtimeInput":{"audio":{"mimeType":"audio/pcm;rate=16000","data":"AQD+/ywB"}}})");
  std::string text;
  const uint8_t four[]{0, 255, 16, 7};
  livewire::append_base64(text, four);
  assert(text == "AP8QBw==");
  assert(livewire::tool_response("a\"", "f", "x\ny") ==
         R"({"toolResponse":{"functionResponses":[{"id":"a\"","name":"f","response":{"result":"x\ny"}}]}})");
  assert(livewire::setup("bad model", "Puck", "", "[]").empty());
}
} // namespace

int main(int argc, char** argv) {
  const std::string_view only = argc > 1 ? argv[1] : "";
  const std::pair<std::string_view, void (*)()> cases[]{
      {"wire", wire}, {"weak_link", weak_link}, {"dead_connection", dead_connection}, {"limits", limits}, {"plain_answer", plain_answer}, {"question_before_connection", question_before_connection},
      {"functions", functions}, {"gaps_and_long_answers", gaps_and_long_answers}, {"failures", failures}, {"turn_taking", turn_taking}, {"faces", faces}, {"long_talk", long_talk}, {"looking", looking}, {"interrupted", interrupted}, {"only_noise", only_noise}, {"speaking_first", speaking_first}};
  int ran = 0;
  for (const auto& [name, run] : cases)
    if (only.empty() || only == name) {
      run();
      ++ran;
      std::cout << "PASS " << name << '\n';
    }
  assert(ran);
}
