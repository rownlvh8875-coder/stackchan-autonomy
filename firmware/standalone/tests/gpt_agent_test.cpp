// SPDX-License-Identifier: MIT
// Offline agent state, notes storage and turn recovery. No network or device.
#include "alarm_chime.hpp"
#include "gpt_agent.hpp"
#include "talk_first.hpp"
#include "standalone_core.hpp"

#undef NDEBUG
#include <cassert>
#include <iostream>

using namespace stackchan::standalone;

struct Kv final : AtomicKv {
  std::vector<uint8_t> data;
  bool fail_commit = false, lose_write = false, fail_read = false;
  int commits = 0;
  std::vector<uint8_t> volume, habits;
  ReadValue read(std::string_view key, size_t max) override {
    if (key == "agent_volume") {
      assert(max == 2);
      return volume.empty() ? ReadValue{ReadCode::missing, {}} : ReadValue{ReadCode::found, volume};
    }
    if (key == "agent_habits") {
      assert(max == 2);
      return habits.empty() ? ReadValue{ReadCode::missing, {}} : ReadValue{ReadCode::found, habits};
    }
    assert(key == "agent_notes" && max == agent::kMaxNotesBytes);
    if (fail_read) return {ReadCode::failure, {}};
    return data.empty() ? ReadValue{ReadCode::missing, {}} : ReadValue{ReadCode::found, data};
  }
  bool commit(std::string_view key, std::span<const uint8_t> bytes) override {
    if (key == "agent_volume") {
      if (!fail_commit) volume.assign(bytes.begin(), bytes.end());
      return !fail_commit;
    }
    if (key == "agent_habits") {
      if (!fail_commit) habits.assign(bytes.begin(), bytes.end());
      return !fail_commit;
    }
    assert(key == "agent_notes" && bytes.size() <= agent::kMaxNotesBytes);
    ++commits;
    if (fail_commit) return false;
    if (!lose_write) data.assign(bytes.begin(), bytes.end());
    return true;
  }
};

constexpr uint64_t kNow = 1798087080; // 2026-12-24 13:38 KST

static std::string ask(GptAgent& a, std::string_view q, uint64_t ms = 1000) {
  auto body = a.request_body("gpt-test", q, ms, kNow);
  assert(body);
  return *body;
}
static AgentReply say(std::string text) {
  AgentReply r;
  r.speech = std::move(text);
  return r;
}
static bool has(const std::string& s, std::string_view part) { return s.find(part) != s.npos; }

static void speech_cleanup() {
  using agent::speakable;
  assert(speakable("**맑음**입니다.\n기온은 `3도`예요. 😀", 120) == "맑음입니다. 기온은 3도예요.");
  assert(speakable("비가 와요 ([기상청](https://a.kr/x)).", 120) == "비가 와요.");
  assert(speakable("[기상청](https://a.kr) 발표", 120) == "기상청 발표");
  assert(speakable("보기 https://a.kr/b 끝", 120) == "보기 끝");
  assert(speakable("눈\xee\x88\x80" "cite\xee\x88\x82turn0\xee\x88\x81 와요", 120) == "눈 와요");
  assert(speakable("첫 문장입니다. 둘째 문장은 조금 깁니다.", 12) == "첫 문장입니다.");
  assert(speakable("아주 긴 한 문장이 계속 이어진다", 10) == "아주 긴 한");
  assert(speakable("bad \xed\xa0\x80", 120).empty() && speakable("\xf0\x9f", 120).empty());
  assert(speakable("  \n ", 120).empty());
  std::string longest;
  for (int i = 0; i < 400; ++i) longest += "가";
  assert(valid_bounded_utf8(speakable(longest, agent::kMaxSpokenChars), agent::kMaxSpokenChars));
  assert(agent::korea_time(kNow) == "2026-12-24 목요일 13:38");
  assert(agent::korea_time(1709218800) == "2024-03-01 금요일 00:00");
}

static void context() {
  Kv kv;
  GptAgent a;
  a.attach(kv);
  auto body = ask(a, "대전 \"날씨\" 알려줘");
  for (const auto part : {R"("store":false)", R"("type":"web_search")", R"("strict":true)",
                          R"("max_tool_calls":2)", R"("effort":"low")", R"(대전 \"날씨\" 알려줘)",
                          "2026-12-24 목요일 13:38", "저장된 메모: 없음"}) assert(has(body, part));
  assert(!has(body, R"("role":"assistant")"));
  assert(a.accept(say("맑고 3도예요."), 2000) == "맑고 3도예요." && a.turns() == 1);
  assert(!a.accept(say("중복"), 2000)); // One reply per request.
  body = ask(a, "그럼 부산은?", 3000);
  assert(has(body, "대전") && has(body, R"("role":"assistant","content":"맑고 3도예요.")"));

  // A failed request leaves no half turn behind.
  body = ask(a, "다시", 4000);
  assert(!has(body, "그럼 부산은?") && a.turns() == 1);
  assert(!a.accept(say(""), 4000) && a.turns() == 1);
  for (int i = 0; i < 9; ++i) {
    (void)ask(a, "질문" + std::to_string(i), 5000);
    assert(a.accept(say("답."), 5000));
  }
  assert(a.turns() == agent::kMaxTurns);
  body = ask(a, "마지막", 5000);
  assert(!has(body, "질문2") && has(body, "질문3") && has(body, "질문8"));
  // Idle and clock rollback both start over.
  body = ask(a, "새 질문", 5000 + agent::kIdleMs);
  assert(!has(body, "질문8") && a.turns() == 0);
  assert(a.accept(say("네."), 700000) && a.turns() == 1);
  (void)ask(a, "이전 시각", 10);
  assert(a.turns() == 0);
  auto bye = say("다음에 또 만나요.");
  bye.end_conversation = true;
  assert(a.accept(bye, 20) && a.turns() == 0);
  assert(!a.request_body("bad\nmodel", "질문", 1, kNow) && !a.request_body("m", "", 1, kNow));

  (void)ask(a, "못 들은 답", 25);
  assert(a.accept(say("안 들림."), 25) && a.turns() == 1);
  a.drop_unheard_turn();
  a.drop_unheard_turn();
  assert(a.turns() == 0 && !has(ask(a, "다시", 26), "안 들림"));

  // The largest admitted conversation still fits the transport bound.
  std::string big;
  for (int i = 0; i < 500; ++i) big += "\xf0\x9f\x98\x80";
  for (int i = 0; i < 8; ++i) { (void)ask(a, big, 30); assert(a.accept(say(std::string(200, 'a')), 30)); }
  assert(ask(a, big, 30).size() <= httpwire::kMaxPreparedJsonBytes);
}

static void notes() {
  Kv kv;
  {
    GptAgent a;
    a.attach(kv);
    auto r = say("기억할게요.");
    r.action = AgentMemoryAction::remember;
    r.note = "집은 노원구";
    // Search results cannot write notes without the owner's own words.
    (void)ask(a, "오늘 뉴스 알려줘");
    assert(a.accept(r, 1) != "기억할게요." && kv.commits == 0 && a.notes().empty());
    (void)ask(a, "집은 노원구라고 기억해 줘");
    assert(a.accept(r, 1) == "기억할게요." && a.notes().size() == 1);
    (void)ask(a, "집은 노원구라고 기억해 줘");
    assert(a.accept(r, 1) && a.notes().size() == 1 && kv.commits == 1); // No duplicate wear.
    r.note = "커피를 좋아함";
    (void)ask(a, "커피 좋아하는 것도 저장해");
    assert(a.accept(r, 1) && a.notes().size() == 2);
  }
  GptAgent a; // After a reboot
  a.attach(kv);
  assert(has(ask(a, "내 집 어디야?"), "1. 집은 노원구") && a.turns() == 0);
  auto forget = say("지웠어요.");
  forget.action = AgentMemoryAction::forget;
  forget.note_number = 7;
  (void)ask(a, "그거 지워 줘");
  assert(a.accept(forget, 1) != "지웠어요." && a.notes().size() == 2);
  forget.note_number = 1;
  (void)ask(a, "집 메모 지워 줘");
  assert(a.accept(forget, 1) == "지웠어요." && a.notes().size() == 1 && a.turns() == 0);
  assert(a.notes()[0].text == "커피를 좋아함");

  auto more = say("기억했어요.");
  more.action = AgentMemoryAction::remember;
  for (auto* fault : {&kv.fail_commit, &kv.lose_write}) {
    *fault = true;
    more.note = "저장 실패";
    (void)ask(a, "기억해");
    assert(a.accept(more, 1) == "메모를 저장하지 못했어요." && a.notes().size() == 1);
    *fault = false;
  }
  for (int i = 0; i < 40; ++i) {
    more.note = "번호 " + std::to_string(i) + " 가나다라마바사아자차카타파하가나다라마바사아자차카타";
    (void)ask(a, "기억해");
    assert(a.accept(more, 1));
  }
  assert(a.notes().size() <= agent::kMaxNotes && kv.data.size() <= agent::kMaxNotesBytes);
  assert(has(ask(a, "뭐 기억해?"), "저장된 메모:"));

  // Damage is not silently replaced, but the owner may clear everything.
  kv.data[7] ^= 1;
  GptAgent damaged;
  damaged.attach(kv);
  assert(!damaged.notes_available() && has(ask(damaged, "안녕"), "읽을 수 없음"));
  const auto before = kv.data;
  (void)ask(damaged, "기억해");
  assert(damaged.accept(more, 1) != "기억했어요." && kv.data == before);
  auto clear = say("모두 지웠어요.");
  clear.action = AgentMemoryAction::forget_all;
  (void)ask(damaged, "메모 전부 삭제해");
  assert(damaged.accept(clear, 1) == "모두 지웠어요." && damaged.notes_available() &&
         damaged.notes().empty() && kv.data.size() == 9);
  damaged.end_session();
  assert(!damaged.attached());

  const std::vector<agent::Note> two{{"가", 20813, false}, {"나", 0, true}};
  auto wire = agent::encode_notes(two);
  assert(agent::decode_notes(wire) == two);
  wire.resize(wire.size() - 1);
  assert(!agent::decode_notes(wire));
  // Notes written by earlier versions stay readable.
  std::vector<uint8_t> old{'A', 'G', 'N', '1', 1, 3};
  for (const char c : std::string("가")) old.push_back(static_cast<uint8_t>(c));
  put32(old, crc32(old));
  const auto read = agent::decode_notes(old);
  assert(read && read->size() == 1 && read->front() == agent::Note{"가"});
}

static LiveCall call(std::string name, std::string text = "", double number = 0) {
  return {"c", std::move(name), std::move(text), number, 0, 0};
}

// The free live service: the robot may keep a note of its own.
static void own_notes() {
  Kv kv;
  GptAgent a;
  a.attach(kv);
  assert(a.habits().remember && a.habits().talk_first);
  const auto remember = [&](std::string text, double number = 0, std::string_view heard = "우리 아들이 발표회를 해") {
    return a.live_call(call("remember", std::move(text), number), heard, 1, kNow);
  };
  assert(remember("아들이 12월 30일에 발표회를 한다") == "했음");
  assert(a.notes().size() == 1 && !a.notes()[0].asked && a.notes()[0].day == agent::korea_day(kNow));
  assert(has(*a.live_setup("gemini-4-live", "Puck", 1, kNow), "1. (12월 24일에 적음) 아들이 12월 30일에"));
  assert(remember("아들이 12월 31일에 발표회를 한다", 1) == "했음" && a.notes().size() == 1);
  // It never writes secrets by itself and never touches what the owner asked for.
  for (const auto* secret : {"현관 비밀번호는 별표", "계좌는 신한", "전화는 010-1234-5678", "카드 1234 5678 9012"})
    assert(remember(secret).starts_with("하지 못했음") && a.notes().size() == 1);
  assert(remember("주차는 지하 2층", 0, "주차는 지하 2층이라고 기억해 줘") == "했음" && a.notes()[1].asked);
  assert(remember("주차는 지하 3층", 2) == "했음" && a.notes().size() == 3 && a.notes()[1].text == "주차는 지하 2층");
  assert(a.live_call(call("forget", "", 1), "오늘 날씨 어때", 1, kNow).starts_with("하지 못했음"));
  // When it is full, the robot's own oldest notes make room.
  for (int i = 0; i < 40; ++i) assert(remember("취미 " + std::to_string(i)) == "했음");
  assert(a.notes().size() <= agent::kMaxNotes && a.notes().back().text == "취미 39");
  assert(std::ranges::count(a.notes(), true, &agent::Note::asked) == 1);

  // The owner switches it off, for good.
  assert(a.live_call(call("set_habit", "remember", 0), "날씨 어때", 1, kNow).starts_with("하지 못했음"));
  assert(a.live_call(call("set_habit", "remember", 0), "이제 알아서 기억하지 마", 1, kNow) == "했음");
  assert(a.live_call(call("set_habit", "talk_first", 0), "먼저 말 걸지 마", 1, kNow) == "했음");
  const auto count = a.notes().size();
  assert(remember("등산을 좋아한다").starts_with("하지 못했음") && a.notes().size() == count);
  GptAgent again;
  again.attach(kv);
  assert(!again.habits().remember && !again.habits().talk_first);
  assert(has(*again.live_setup("gemini-4-live", "Puck", 1, kNow), "스스로 기억하기는 꺼짐, 먼저 말 걸기는 꺼짐"));
  kv.habits[1] ^= 1; // A damaged choice counts as "no".
  GptAgent damaged;
  damaged.attach(kv);
  assert(!damaged.habits().remember && !damaged.habits().talk_first);
}

static void talks_first() {
  Kv kv;
  GptAgent a;
  a.attach(kv);
  assert(has(GptAgent::first_words(kNow), "2026-12-24 목요일 13:38"));
  a.live_spoke_first("수영은 어땠어요?", 5000);
  assert(a.conversation_open() && a.turns() == 1 && a.last_talk_ms() == 5000);
  assert(has(*a.live_setup("gemini-4-live", "Puck", 6000, kNow), "너: 수영은 어땠어요?"));
  // On a slow link it speaks less.
  assert(has(*a.live_setup("gemini-4-live", "Puck", 6000, kNow), "120자까지"));
  assert(has(*a.live_setup("gemini-4-live", "Puck", 6000, kNow), "사흘"));
  assert(has(*a.live_setup("gemini-4-live", "Puck", 6000, kNow, true), "나흘은 4일"));
  assert(has(*a.live_setup("gemini-4-live", "Puck", 6000, kNow, true), "60자를 넘기지"));
  a.live_spoke_first("", 7000);
  assert(!a.conversation_open() && a.turns() == 1);

  assert(agent::asks_to_look("이거 뭐야?") && agent::asks_to_look("이것 좀 읽어 줘"));
  assert(!agent::asks_to_look("오늘 회의가 많았어") && !agent::asks_to_look(""));

  constexpr uint64_t minute = 60'000, hour = 60 * minute;
  const auto at = [](unsigned h, unsigned m) { return kNow - kNow % 86400 + h * 3600ULL + m * 60 - 9 * 3600; };
  const uint64_t noon = at(12, 0);
  const auto talked = [&](TalkFirst& t, uint64_t now, uint64_t& loud) { // Ten seconds of talking.
    for (int i = 0; i < 10; ++i) t.hear(loud += 1000, now - 10'000 + static_cast<uint64_t>(i) * 1000);
  };
  TalkFirst t;
  uint64_t loud = 0;
  t.hear(0, 0);
  talked(t, 5 * minute, loud);
  assert(!t.due(true, 0, 5 * minute + 5000, noon)); // Just switched on.
  talked(t, 30 * minute, loud);
  assert(!t.due(true, 0, 30 * minute + 1000, noon)); // Never into a conversation.
  assert(t.due(true, 0, 30 * minute + 5000, noon));
  assert(!t.due(false, 0, 30 * minute + 5000, noon));
  assert(!t.due(true, 0, 32 * minute, noon)); // They may have left.
  assert(!t.due(true, 29 * minute, 30 * minute + 5000, noon)); // Just talked.
  for (const auto when : {at(8, 59), at(20, 30), at(23, 0), at(3, 0)}) assert(!t.due(true, 0, 30 * minute + 5000, when));
  for (const auto when : {at(9, 0), at(20, 29)}) assert(t.due(true, 0, 30 * minute + 5000, when));
  t.tried(30 * minute, noon);
  talked(t, 60 * minute, loud);
  assert(!t.due(true, 0, 60 * minute + 5000, noon + 1800));
  talked(t, 4 * hour, loud);
  assert(t.due(true, 0, 4 * hour + 5000, noon + 3 * 3600));
  t.tried(4 * hour, noon + 3 * 3600);
  talked(t, 8 * hour, loud);
  assert(!t.due(true, 0, 8 * hour + 5000, noon + 7 * 3600)); // Twice a day.
  talked(t, 24 * hour, loud);
  assert(t.due(true, 0, 24 * hour + 5000, noon + 24 * 3600));
  TalkFirst quiet; // A door now and then is nobody to talk to.
  quiet.hear(0, 0);
  for (uint64_t i = 1; i < 30; ++i) {
    quiet.hear(i * 300, i * 4 * minute);
    quiet.hear(i * 300, i * 4 * minute + 5000);
    assert(!quiet.due(true, 0, i * 4 * minute + 5000, noon));
    quiet.hear(i * 300, i * 4 * minute + 3 * minute + 30'000);
  }
}

static void loudness() {
  Kv kv;
  const auto level = [&kv] { GptAgent robot; robot.attach(kv); return robot.volume(); };
  GptAgent a;
  a.attach(kv);
  assert(a.volume() == speaker::kDefaultLevel);
  auto r = say("소리를 키웠어요.");
  r.volume = 9;
  assert(has(ask(a, "소리 좀 키워 줘"), "지금은 7단계다"));
  assert(a.accept(r, 1000) == "소리를 키웠어요." && a.volume() == 9 && level() == 9);
  assert(has(ask(a, "소리 줄여 줘"), "지금은 9단계다"));
  // A timer and the loudness may come in one sentence.
  r.volume = 4;
  r.timer = AgentTimerAction::set;
  r.timer_seconds = 60;
  assert(a.accept(r, 1000) && a.volume() == 4 && level() == 4 && a.timer_due(61'000));
  r.timer = AgentTimerAction::none;
  // Only the owner's own words may change it, and only to a real step.
  (void)ask(a, "오늘 날씨 어때");
  r.volume = 10;
  assert(has(*a.accept(r, 1000), "소리 키워 줘") && a.volume() == 4);
  (void)ask(a, "소리 백으로 해 줘");
  r.volume = 255;
  assert(has(*a.accept(r, 1000), "10단계까지") && a.volume() == 4 && level() == 4);
  // Used at once, but never reported as kept when the write failed.
  kv.fail_commit = true;
  (void)ask(a, "더 크게 말해 줘");
  r.volume = 6;
  assert(has(*a.accept(r, 1000), "저장하지 못해서") && a.volume() == 6 && level() == 4);
  for (const std::vector<uint8_t>& broken : {std::vector<uint8_t>{7}, {0, 255}, {11, 244}, {5, 5}}) {
    kv.volume = broken;
    assert(level() == speaker::kDefaultLevel);
  }
}

static void extras() {
  Kv kv;
  GptAgent a;
  a.attach(kv);
  assert(!a.conversation_open() && !a.timer_due(~0ULL));
  auto body = ask(a, "안녕");
  assert(has(body, R"("timer")") && has(body, R"("surprised")") && !has(body, "부르는 말 없이"));
  auto r = say("3분 뒤에 알려 드릴게요.");
  r.face = RobotFace::happy;
  r.timer = AgentTimerAction::set;
  r.timer_seconds = 180;
  assert(a.accept(r, 10'000) && a.face() == RobotFace::happy && a.conversation_open());
  a.question_opened(true);
  body = ask(a, "얼마나 남았어?", 70'000);
  assert(has(body, "진행 중인 타이머: 120초 남음") && has(body, "부르는 말 없이"));
  // Speech that was not for the robot gets no answer and closes the window.
  auto ignored = say("");
  ignored.end_conversation = true;
  assert(!a.accept(ignored, 70'000) && !a.conversation_open());
  assert(!a.timer_due(189'999) && a.timer_due(190'000) && !a.timer_due(190'001));

  a.question_opened(false);
  assert(!has(ask(a, "타이머 취소", 200'000), "부르는 말 없이"));
  r.timer = AgentTimerAction::cancel;
  assert(a.accept(r, 200'000) == "지금 맞춰진 타이머가 없어요.");
  r.timer = AgentTimerAction::set;
  for (const uint32_t bad : {0U, 4U, 43'201U}) {
    r.timer_seconds = bad;
    (void)ask(a, "타이머", 200'000);
    assert(a.accept(r, 200'000) == "타이머는 5초에서 12시간 사이로 맞출 수 있어요.");
    assert(!a.timer_due(~0ULL));
  }
  r.timer_seconds = 60;
  (void)ask(a, "1분", 200'000);
  assert(a.accept(r, 200'000));
  r.timer_seconds = 5;
  (void)ask(a, "아니 5초", 201'000);
  assert(a.accept(r, 201'000) && a.timer_due(206'000) && !a.timer_due(270'000)); // Replaced.
  (void)ask(a, "5초", 300'000);
  assert(a.accept(r, 300'000) && a.conversation_open());
  a.drop_unheard_turn();
  assert(!a.conversation_open());
  a.end_session();
  assert(!a.timer_due(~0ULL));

  const auto chime = alarm_chime();
  assert(chime.size() == 57'600 && chime.front() == 0 && chime.back() == 0);
  assert(std::ranges::all_of(chime, [](int v) { return v <= kAlarmPeak && v >= -kAlarmPeak; }));
  assert(std::ranges::any_of(chime, [](int v) { return v > kAlarmPeak / 2; }));

  // The owner's rate choice changes only the one-minute window.
  auto ledger = BudgetLedger::fresh();
  const auto save = [](auto) { return true; };
  for (int i = 0; i < 6; ++i) assert(ledger.reserve(kNow + i, true, save, 6));
  assert(!ledger.reserve(kNow + 6, true, save, 6) && ledger.wait_seconds(kNow + 6, 6) == 54U);
  for (int i = 6; i < 30; ++i) assert(ledger.reserve(kNow + 10 * i, true, save, 6));
  assert(!ledger.reserve(kNow + 1000, true, save, 6)); // Hourly limit
}

static void recovery() {
  const auto thinking = [] {
    Session s;
    s.boot(0, true, true);
    s.cloud_enable(true);
    const auto epoch = *s.wake(10);
    assert(s.speech_started(20, epoch) && s.recorded(30, epoch, true, true, true));
    assert(s.transcribed(40, epoch, true) && s.state() == State::think);
    return s;
  };
  auto s = thinking();
  const auto epoch = s.epoch();
  assert(!s.thought(50, epoch, false) && s.state() == State::error && s.cloud_failed());
  assert(s.recover_cloud_failure(60) && s.state() == State::cooldown && !s.cloud_failed());
  assert(!s.thought(70, epoch, true)); // A late reply is inert.
  s.tick(2559);
  assert(s.state() == State::cooldown && !s.wake(2559));
  assert(s.wake(2560) && !s.recover_cloud_failure(2561));

  s = thinking();
  s.tick(30040);
  assert(s.cloud_failed()); // Stage deadline
  s = thinking();
  s.tick(39);
  assert(s.state() == State::error && !s.recover_cloud_failure(100)); // Clock rollback
  s = thinking();
  (void)s.thought(50, s.epoch(), false);
  s.stop();
  assert(!s.recover_cloud_failure(60) && s.state() == State::stopped);
  s = thinking();
  assert(s.thought(50, s.epoch(), true) && s.synthesized(60, s.epoch(), true));
  assert(!s.played(70, s.epoch(), false) && !s.recover_cloud_failure(80)); // Speaker fault
}

// Real local policy and store, with the tool request supplied by a fake model.
// A negative preference is data, not an instruction to refuse the action.
static void everyday_korean() {
  for (const auto* heard : {"지금 뭐가 보여?", "사진 한 장 찍어 줘", "저거 뭐야?", "나 어때 보여?"})
    assert(agent::asks_to_look(heard));

  const auto saves = [](std::string_view heard, bool requested) {
    Kv kv;
    GptAgent a;
    a.attach(kv);
    // Explicit saves must also work with automatic notes turned off.
    if (requested) assert(a.live_call(call("set_habit", "remember", 0), "알아서 기억하지 마", 10) == "했음");
    const auto result = a.live_call(call("remember", "시험 메모"), heard, 100, kNow);
    return result == "했음" && a.notes().size() == 1 && a.notes()[0].asked == requested;
  };
  assert(saves("나 오이 싫어하는 거 기억해 줘", true));
  assert(saves("나는 오이를 싫어해", false));
  assert(saves("내일 병원 가는 거 잊지 마", true));
  assert(saves("메모 좀 해 줘", true));
  assert(saves("내일 약속 잊어버리지 마", true));
  for (const auto* fact : {"나는 커피를 마시지 않아", "여긴 주차가 안 돼", "바둑을 그만뒀어",
                           "커피 말고 차를 좋아해", "나는 사진 찍는 게 싫어"})
    assert(saves(fact, false));
  assert(saves("저녁엔 커피를 마시지 않아. 기억해 줘", true));

  Kv kv;
  GptAgent a;
  a.attach(kv);
  const auto ok = [&](LiveCall cmd, std::string_view heard) {
    a.live_question();
    return !a.live_call(cmd, heard, 100, kNow).starts_with("하지 못했음");
  };
  assert(ok(call("set_volume", "", 8), "잘 안 들려") && a.volume() == 8);
  assert(ok(call("set_volume", "", 5), "볼륨 5로 해 줘") && a.volume() == 5);
  assert(ok(call("set_timer", "", 180), "라면 3분 재 줘") && a.timer_due(180100));
  assert(ok(call("set_timer", "", 300), "5분 후에 불러 줘") && a.timer_due(300100));
  assert(ok(call("remember", "시험"), "시험 기억해 줘") && a.notes().size() == 1);
  assert(ok(call("forget", "", 1), "그거 지워 줘") && a.notes().empty());
  assert(ok(call("set_habit", "talk_first", 0), "먼저 말 걸지 마") && !a.habits().talk_first);
  assert(ok(call("set_habit", "talk_first", 1), "이제 먼저 말 걸어도 돼") && a.habits().talk_first);
}

static void live_intent() {
  Kv kv;
  GptAgent a;
  a.attach(kv);
  const auto ok = [&](LiveCall cmd, std::string_view heard) {
    return !a.live_call(cmd, heard, 200, kNow).starts_with("하지 못했음");
  };
  assert(ok(call("remember", "등산"), "등산 좋아해"));
  assert(!a.notes().front().asked);
  assert(ok(call("remember", "등산"), "등산 기억해 줘"));
  assert(a.notes().front().asked && a.notes().size() == 1);
  assert(!ok(call("forget_all"), "무엇을 기억하고 있어?"));
  assert(!ok(call("forget", "", 1), "메모 지우지 마"));
  for (const auto* refusal : {"기억하지 마", "기억하지 말아 줘", "메모하지 마", "그건 저장하지 마"})
    assert(!ok(call("remember", "요리"), refusal));
  assert(!ok(call("forget", "", 1), "내일 병원 가는 거 잊지 마"));
  assert(!ok(call("forget", "", 1), "그거 지우지 마"));
  assert(!ok(call("forget_all"), "메모 전부 삭제하지 마"));
  assert(!ok(call("remember", "보호"), "비밀 번호는 기억해 줘"));
  assert(!ok(call("remember", "요리"), "뭘 기억해?"));
  assert(!ok(call("remember", "산책"), "오늘은 저장 안 해도 돼"));
  assert(!ok(call("set_habit", "remember", 1), "내 얘기를 기억해 줘"));
  assert(!ok(call("set_habit", "remember", 0), "어제 저장한 기억은 지우지 마"));
  for (const auto* unrelated : {"오늘은 어때?", "오늘 기분 어때?", "초콜릿이 좋아"})
    assert(!ok(call("set_timer", "", 60), unrelated));
  assert(!ok(call("set_timer", "", 60), "타이머 맞추지 마"));
  assert(!ok(call("set_timer", "", 60), "타이머가 얼마나 남았어?"));
  assert(!ok(call("set_volume", "", 9), "볼륨 올리지 말아 줘"));
  assert(!ok(call("set_habit", "talk_first", 1), "먼저 말 걸지 마"));
  assert(ok(call("set_timer", "", 60), "1분 타이머 맞춰 줘"));
  assert(!ok(call("cancel_timer"), "타이머 얼마나 남았지?"));
  assert(ok(call("cancel_timer"), "타이머 취소해 줘"));
  assert(a.notes().size() == 1 && !ok(call("forget_all"), "메모를 모두 지워 줘"));
  a.question_opened(true);
  a.live_question();
  assert(a.live_call(call("forget_all"), "메모 전체 삭제 확인", 30201).starts_with("하지 못했음"));
  assert(a.notes().size() == 1);
  a.live_question();
  assert(!ok(call("forget_all"), "메모를 모두 지워 줘"));
  a.question_opened(false);
  a.live_question();
  assert(!ok(call("forget_all"), "메모 전체 삭제 확인"));
  a.live_answered("등산", "좋아요", 180);
  assert(!ok(call("forget_all"), "메모를 모두 지워 줘"));
  assert(!ok(call("forget_all"), "메모 전체 삭제 확인") && a.notes().size() == 1);
  a.question_opened(true);
  a.live_question();
  assert(ok(call("forget_all"), "메모 전체 삭제 확인") && a.notes().empty());
  assert(!ok(call("remember", "등산"), "등산 좋아해"));
  a.live_failed(); // No playback after the deletion. A fresh setup must not resurrect it.
  assert(a.turns() == 0 && !has(*a.live_setup("gemini-4-live", "Puck", 250, kNow), "등산"));
  for (const auto* refusal : {"카메라 켜지 마", "사진 찍지 마", "찍지 말아 줘", "카메라 좀 꺼 줘",
                              "카메라로 보지 마", "이것 좀 봐 주지 마"})
    assert(!agent::asks_to_look(refusal));
  assert(agent::asks_to_look("이거 좀 봐 줘"));
}

static void conversation_boundaries() {
  Kv kv;
  GptAgent a;
  a.attach(kv);
  for (const auto* text : {"나 지금 바빠.", "나중에 얘기하자", "오늘은 여기까지", "이제 그만하자", "잠깐만, 이따가 얘기하자.",
                           "미안, 나중에 얘기하자."}) {
    a.live_question();
    a.live_answered(text, "알겠어요.", 500);
    assert(!a.conversation_open());
  }
  for (const auto* text : {"너 지금 바빠?", "지금 바빠도 하나만 알려 줘", "바빠서 힘들었어", "타이머만 그만해",
                           "오늘은 여기까지 왔어", "내일 얘기하자는 게 무슨 뜻이야?"}) {
    a.live_question();
    a.live_answered(text, "네.", 600);
    assert(a.conversation_open());
  }
  // A cut needs the normal guarded handoff, even after a closing phrase.
  a.live_answered("지금 바빠", "알겠어요.", 700, 50);
  assert(a.conversation_open());
  for (const auto* text : {"뭘 기억하고 있어?", "내가 뭘 좋아하는지 기억해?", "전에 뭐라고 했는지 기억나?",
                           "내 취미 기억하지?", "저장한 메모가 뭐야?", "메모 목록 읽어 줘", "나 기억해?", "제 취미 기억하세요?"}) {
    a.live_question();
    assert(a.live_call(call("remember", "잘못된 내용"), text, 800, kNow).starts_with("하지 못했음"));
  }
  assert(kv.commits == 0 && a.notes().empty());
  assert(a.live_call(call("remember", "연습"), "이건 꼭 기억하세요.", 900, kNow) == "했음");
  for (const auto* text : {"사진이란 뭐야?", "한국의 수도가 뭐야?", "무슨 색을 좋아해?", "오늘은 무슨 요일이야?",
                           "부산은 어때?", "조금 있다가 다시 봐", "사진 촬영하지 말고 설명해 줘", "카메라 가격 알아봐 줘",
                           "내 메모 좀 읽어 줘", "카메라 안 켜고 이거 뭐야?", "이거 보지 말고 알려 줘",
                           "이거 가격 찾아봐 줘", "이거 알아봐 줘", "사진 찍어 주지 마", "카메라를 켜지 마"})
    assert(!agent::asks_to_look(text));
  for (const auto* text : {"내가 들고 있는 게 뭐야?", "이거 무슨 색이야?", "이 글씨 좀 읽어 줘", "지금 뭐가 보여?",
                           "카메라로 확인해 줘", "눈앞에 뭐가 보이니?", "앞에 컵이 몇 개 있어?", "나 어때 보여?"})
    assert(agent::asks_to_look(text));
}

static void visual_request_boundaries() {
  for (auto prefix : {"촬영하지 말고 ", "사진 찍지 말고 ", "카메라 쓰지 말고 ", "카메라 없이 ", "카메라 안 쓰고 ",
                      "사진 없이 ", "카메라 켜지 말고 ", "카메라 켤 필요 없어. ", "사진 필요 없어. ", "찍으면 안 돼. ",
                      "카메라는 꺼 줘. ", "카메라 켜면 안 돼. ", "사진 찍을 필요 없어. ", "카메라 사용하지 마. "})
    for (auto request : {"이거 뭐야?", "이 글씨 좀 읽어 줘", "지금 뭐가 보여?"})
      assert(!agent::asks_to_look(std::string(prefix) + request));
  for (auto text : {"사진 찍어도 돼?", "사진 찍어 본 적 있어?", "사진 찍어 주지 않아도 돼", "사진 찍어 달라는 뜻이 아니야",
                    "내가 사진 찍어 줄게", "내가 사진 찍어 봤어", "오늘 기분이 어때?", "이거 얼마인지 알아봐 줘",
                    "사진 찍어 줘를 영어로 뭐라고 해?", "사진 찍어 줘 취소", "카메라 켜 줘 취소"})
    assert(!agent::asks_to_look(text));
  for (auto text : {"카메라로 좀 봐 줘", "내 손에 든 게 뭐야?", "이거 사진 한 장 찍어 줘", "이거 뭐라고 써 있어?",
                    "앞에 무슨 색이 보여?", "이거 무슨 색이야?", "이거 봐줘", "지금 뭐가 보이니?"})
    assert(agent::asks_to_look(text));
}

static void quiet_today() {
  Kv kv;
  GptAgent a;
  a.attach(kv);
  const auto off = call("set_habit", "talk_first", 0);
  const auto on = call("set_habit", "talk_first", 1);
  const auto today = "오늘은 먼저 말 걸지 마";
  assert(a.live_call(off, today, 1, kNow) == "했음");
  assert(kv.habits.empty() && a.habits().talk_first);
  constexpr auto midnight = kNow + (10 * 60 + 22) * 60;
  assert(!a.can_talk_first(kNow) && !a.can_talk_first(midnight - 1));
  assert(a.can_talk_first(midnight));
  assert(a.live_call(on, today, 2, kNow).starts_with("하지 못했음"));
  assert(a.live_call(off, today, 3, 0).starts_with("하지 못했음"));
  assert(a.live_call(off, "오늘은 먼저 말 걸지 마라고 하면 어떻게 돼?", 4, kNow).starts_with("하지 못했음"));
  assert(kv.habits.empty());
  assert(a.live_call(on, "다시 먼저 말 걸어도 돼", 5, kNow) == "했음" && a.can_talk_first(kNow));
  assert(a.live_call(off, "먼저 말 걸지 마", 6, kNow) == "했음");
  const auto saved = kv.habits;
  assert(a.live_call(off, "오늘만 먼저 말을 걸지 말아 줘", 7, kNow) == "했음");
  assert(!a.can_talk_first(midnight) && kv.habits == saved && !saved.empty());
}

int main() {
  visual_request_boundaries();
  quiet_today();
  conversation_boundaries();
  everyday_korean();
  live_intent();
  speech_cleanup();
  context();
  notes();
  own_notes();
  talks_first();
  extras();
  loudness();
  recovery();
  std::cout << "GPT agent offline PASS\n";
}
