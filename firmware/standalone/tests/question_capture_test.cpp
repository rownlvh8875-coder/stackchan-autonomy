// SPDX-License-Identifier: MIT
#include "question_capture.hpp"
#include "k151_question_pcm.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <iostream>

using namespace stackchan::standalone;

namespace {
std::array<int16_t, QuestionCapture::kMaxSamples> psram;
enum class Placement { external, exhausted, internal, partial };
Placement placement=Placement::external;
int allocations=0, releases=0;
bool in_use=false;
}

extern "C" void* heap_caps_malloc(size_t size, uint32_t caps) {
  assert(size==psram.size()*sizeof(int16_t));
  assert(caps==(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) && !in_use);
  ++allocations;
  if(placement==Placement::exhausted)return nullptr;
  in_use=true;
  return psram.data();
}
extern "C" void heap_caps_free(void* ptr) {
  assert(ptr==psram.data() && in_use);
  ++releases;
  in_use=false;
}
extern "C" bool esp_ptr_external_ram(const void* ptr) {
  assert(ptr==psram.data() || ptr==&psram.back());
  return placement==Placement::external ||
         (placement==Placement::partial && ptr==psram.data());
}

int main() {
  std::array<int16_t, QuestionCapture::kFrame> speech{}, silence{};
  speech.fill(2000);
  {
    // Conversation mode: quiet speech in a calm room starts a question, and a
    // single click does not end it.
    std::array<int16_t, QuestionCapture::kFrame> murmur{}, hum{}, soft{};
    murmur.fill(20);
    hum.fill(60);
    soft.fill(160);
    const auto open = [](QuestionCapture& cap, const auto& room) {
      cap.answer_long_questions(true);
      cap.reset(QuestionCapture::Start::after_quiet);
      for (size_t i = 0; i < QuestionCapture::kInitialQuietFrames; ++i)
        assert(cap.status() == CaptureResult::awaiting_quiet && cap.push(room, false, false) != CaptureResult::rejected);
      assert(cap.status() == CaptureResult::listening);
    };
    QuestionCapture cap;
    open(cap, murmur);
    for (int i = 0; i < 3; ++i) (void)cap.push(soft, false, false);
    assert(cap.status() == CaptureResult::speech_started);
    for (size_t i = 0; i < 2 * QuestionCapture::kPatientEndFrames; ++i)
      assert(cap.push(murmur, false, false) == CaptureResult::speech_started);
    for (size_t i = 3; i < QuestionCapture::kMinVoicedFrames; ++i) (void)cap.push(soft, false, false);
    for (size_t i = 0; i < QuestionCapture::kPatientEndFrames; ++i) (void)cap.push(murmur, false, false);
    assert(cap.status() == CaptureResult::ready);
    // A breath between two clauses does not end the question.
    open(cap, murmur);
    for (size_t i = 0; i < QuestionCapture::kMinVoicedFrames; ++i) (void)cap.push(soft, false, false);
    for (int i = 0; i < 40; ++i) // 800 ms
      assert(cap.push(murmur, false, false) == CaptureResult::speech_started);
    for (size_t i = 0; i < QuestionCapture::kMinVoicedFrames; ++i) (void)cap.push(soft, false, false);
    for (size_t i = 1; i < QuestionCapture::kPatientEndFrames; ++i)
      assert(cap.push(murmur, false, false) == CaptureResult::speech_started);
    assert(cap.push(murmur, false, false) == CaptureResult::ready);
    { // Understood words change how long a pause may be, for this question only.
      const auto pause = [&](QuestionCapture& c, int voiced, size_t frames, bool words) {
        for (int i = 0; i < voiced; ++i) (void)c.push(soft, false, false);
        size_t quiet = 0;
        do {
          if (quiet == 25) c.end_after(frames, words);
          ++quiet;
        } while (c.push(murmur, false, false) == CaptureResult::speech_started);
        assert(c.status() == CaptureResult::ready && c.pause_frames() == quiet);
        assert(c.audio().size() >= (static_cast<size_t>(voiced) + QuestionCapture::kKeptEndFrames) * QuestionCapture::kFrame);
        return quiet;
      };
      QuestionCapture c;
      open(c, murmur);
      assert(pause(c, 20, 30, true) == 30);
      open(c, murmur);
      assert(pause(c, 20, 70, true) == 70);
      open(c, murmur);
      assert(pause(c, 5, 40, true) == 40); // A short yes.
      open(c, murmur);
      assert(pause(c, 20, 0, true) == QuestionCapture::kShortestEndFrames);
      open(c, murmur);
      for (int i = 0; i < 20; ++i) (void)c.push(soft, false, false);
      assert(c.voice_run() == 17 && c.pause_frames() == 0);
      // A longer story fits when the sound is sent while it is spoken.
      for (const bool story : {false, true}) {
        c.allow_stories(story);
        open(c, murmur);
        size_t frames = 0;
        do ++frames; while (c.push(soft, false, false) != CaptureResult::ready);
        assert(frames * QuestionCapture::kFrame == (story ? QuestionCapture::kStorySamples : QuestionCapture::kLongQuestionSamples));
      }
    }
    // Only a click: closed after three seconds, so the turn cannot hang.
    open(cap, murmur);
    for (int i = 0; i < 3; ++i) (void)cap.push(soft, false, false);
    size_t waited = 3;
    while (cap.push(murmur, false, false) == CaptureResult::speech_started) ++waited;
    assert(cap.status() == CaptureResult::ready && waited + 1 == QuestionCapture::kMaxSparseSamples / QuestionCapture::kFrame);
    {
      // The half second before the voice is kept, and no more than that.
      std::array<int16_t, QuestionCapture::kFrame> onset{};
      onset.fill(50);
      QuestionCapture early;
      open(early, murmur);
      for (int i = 0; i < 40; ++i) (void)early.push(murmur, false, false);
      for (int i = 0; i < 5; ++i) assert(early.push(onset, false, false) == CaptureResult::listening);
      for (size_t i = 0; i < QuestionCapture::kMinVoicedFrames; ++i) (void)early.push(soft, false, false);
      for (size_t i = 0; i < QuestionCapture::kPatientEndFrames; ++i) (void)early.push(murmur, false, false);
      const auto heard = early.audio();
      constexpr auto frame = QuestionCapture::kFrame;
      assert(heard.size() == QuestionCapture::kLeadSamples +
                                 (QuestionCapture::kMinVoicedFrames + QuestionCapture::kKeptEndFrames) * frame);
      assert(heard[0] == 20 && heard[20 * frame - 1] == 20 && heard[20 * frame] == 50 && heard[25 * frame] == 160);
    }
    // In a noisier room the same soft sound stays below the raised level, and the
    // next question starts from the default level again.
    open(cap, hum);
    for (int i = 0; i < 9; ++i) assert(cap.push(soft, false, false) == CaptureResult::listening);
    cap.reset(QuestionCapture::Start::immediate);
    for (int i = 0; i < 9; ++i) assert(cap.push(soft, false, false) == CaptureResult::listening);
  }
  {
    QuestionCapture cap;
    for (int i = 0; i < 4; ++i)
      assert(cap.push(silence, false, false) == CaptureResult::listening);
    for (int i = 0; i < 2; ++i)
      assert(cap.push(speech, false, false) == CaptureResult::listening);
    assert(cap.push(speech, false, false) == CaptureResult::speech_started);
    assert(cap.audio().empty()); // No premature API dispatch.
    for (int i = 0; i < 4; ++i)
      assert(cap.push(speech, false, false) == CaptureResult::speech_started);
    for (size_t i = 0; i < QuestionCapture::kEndFrames - 1; ++i)
      assert(cap.push(silence, false, false) == CaptureResult::speech_started);
    assert(cap.push(silence, false, false) == CaptureResult::ready);
    assert(cap.audio().size() == 7 * QuestionCapture::kFrame);
    assert(cap.push(speech, false, false) == CaptureResult::ready);
    // STOP arriving after end-of-speech must still destroy ready audio.
    assert(cap.push(silence, true, false) == CaptureResult::rejected);
    assert(cap.audio().empty());
    cap.reset();
    assert(cap.audio().empty() && cap.status() == CaptureResult::listening);
  }
  {
    QuestionCapture cap;
    assert(cap.push(speech, true, false) == CaptureResult::rejected);
    assert(cap.audio().empty());
    assert(cap.push(speech, false, false) == CaptureResult::rejected);
  }
  {
    QuestionCapture cap;
    assert(cap.push(speech, false, true) == CaptureResult::rejected);
  }
  {
    QuestionCapture cap;
    const std::array<int16_t, 1> malformed{1};
    assert(cap.push(malformed, false, false) == CaptureResult::rejected);
  }
  {
    QuestionCapture cap;
    for (size_t i = 0; i < QuestionCapture::kMaxFrames; ++i)
      assert(cap.push(silence, false, false) == CaptureResult::listening);
    assert(cap.push(silence, false, false) == CaptureResult::rejected);
  }
  {
    QuestionCapture cap(0);
    assert(cap.push(speech, false, false) == CaptureResult::rejected);
  }
  for(const auto failure : {Placement::exhausted, Placement::internal, Placement::partial}) {
    placement=failure;
    const int before=releases;
    QuestionCapture cap(300,k151_allocate_question_pcm);
    assert(!cap.prepare() && !in_use && cap.audio().empty());
    assert(releases==before+(failure==Placement::exhausted?0:1));
  }
  placement=Placement::external;
  {
    const int before=allocations;
    psram.fill(-1);
    QuestionCapture cap(300,k151_allocate_question_pcm);
    assert(cap.prepare() && cap.prepare() && allocations==before+1);
    assert(cap.push(speech,false,false)==CaptureResult::listening);
    assert(cap.push(silence,false,false)==CaptureResult::listening);
    assert(psram[0]==0 && psram[speech.size()-1]==0);
    for(size_t i=0;i<QuestionCapture::kStartFrames;++i)cap.push(speech,false,false);
    const size_t voiced=QuestionCapture::kStartFrames*speech.size();
    for(size_t i=0;i<QuestionCapture::kEndFrames;++i)cap.push(silence,false,false);
    assert(cap.audio().data()==psram.data() && cap.audio().size()==voiced);
    assert(psram[voiced-1]==2000 && psram[voiced]==0);
    assert(allocations==before+1 && in_use);
    cap.reset();
    assert(!in_use && psram[0]==0 && psram[voiced-1]==0);
    assert(cap.prepare());
    assert(cap.push(speech,false,false)==CaptureResult::listening);
  }
  assert(!in_use && psram[0]==0 && psram[speech.size()-1]==0);
  {
    const int before=allocations;
    QuestionCapture cap(300,k151_allocate_question_pcm);
    for(size_t i=0;i<QuestionCapture::kMaxFrames;++i) {
      const auto result=cap.push(speech,false,false);
      assert(result!=CaptureResult::rejected);
    }
    assert(psram.back()==2000 && allocations==before+1);
    assert(cap.push(speech,false,false)==CaptureResult::rejected);
    assert(!in_use && psram.front()==0 && psram.back()==0);
  }
  {
    QuestionCapture cap(300, k151_allocate_question_pcm, QuestionCapture::Start::after_quiet);
    assert(cap.prepare());
    for (int cycle = 0; cycle < 2; ++cycle) {
      assert(cap.status() == CaptureResult::awaiting_quiet && cap.audio().empty());
      for (size_t i = 1; i < QuestionCapture::kInitialQuietFrames; ++i)
        assert(cap.push(silence, false, false) == CaptureResult::awaiting_quiet);
      // A single active frame invalidates the interrupted quiet interval.
      assert(cap.push(speech, false, false) == CaptureResult::awaiting_quiet);
      for (size_t i = 1; i < QuestionCapture::kInitialQuietFrames; ++i)
        assert(cap.push(silence, false, false) == CaptureResult::awaiting_quiet);
      assert(cap.push(silence, false, false) == CaptureResult::listening);
      cap.reset();
    }
  }
  {
    // People who talk farther away do not keep a question open, and a clap does not
    // hide the voice after it.
    std::array<int16_t, QuestionCapture::kFrame> near{}, far{}, clap{};
    near.fill(2000); far.fill(400); clap.fill(12000);
    QuestionCapture cap(300, QuestionCapture::allocate_host_pcm);
    cap.answer_long_questions(true);
    const auto feed = [&](const auto& pcm, int frames) {
      auto last = cap.status();
      for (int i = 0; i < frames; ++i) last = cap.push(pcm, false, false);
      return last;
    };
    assert(feed(near, 40) == CaptureResult::speech_started && cap.pause_frames() == 0);
    assert(feed(far, 49) == CaptureResult::speech_started && cap.pause_frames() == 49);
    assert(feed(far, 1) == CaptureResult::ready);
    cap.reset();
    assert(feed(near, 5) == CaptureResult::speech_started && feed(clap, 2) == CaptureResult::speech_started);
    assert(feed(near, 30) == CaptureResult::speech_started);
    assert(cap.pause_frames() == 0 && feed(far, 50) == CaptureResult::ready);
    cap.reset(); // The same voice alone is a question.
    assert(feed(far, 40) == CaptureResult::speech_started && cap.pause_frames() == 0);
  }
  {
    // A reply that begins before the quiet after an answer is over.
    std::array<int16_t, QuestionCapture::kFrame> near{}, first{}, echo{};
    near.fill(2000); first.fill(1777); echo.fill(500);
    QuestionCapture cap(300, QuestionCapture::allocate_host_pcm, QuestionCapture::Start::after_quiet);
    cap.answer_long_questions(true);
    const auto feed = [&](const auto& pcm, int frames) {
      auto last = cap.status();
      for (int i = 0; i < frames; ++i) last = cap.push(pcm, false, false);
      return last;
    };
    // Nobody has asked anything yet: only quiet opens the question.
    cap.reset(QuestionCapture::Start::after_answer);
    assert(feed(near, 40) == CaptureResult::awaiting_quiet);
    assert(feed(silence, 25) == CaptureResult::listening);
    assert(feed(near, 40) == CaptureResult::speech_started);
    assert(feed(silence, 50) == CaptureResult::ready);
    // Soft sounds and one short click still do not.
    cap.reset(QuestionCapture::Start::after_answer);
    echo.fill(450);
    assert(feed(echo, 100) == CaptureResult::awaiting_quiet);
    assert(feed(near, 8) == CaptureResult::awaiting_quiet);
    assert(feed(silence, 25) == CaptureResult::listening && cap.recorded().empty());
    // A voice as loud as before does, with its first syllable.
    cap.reset(QuestionCapture::Start::after_answer);
    assert(feed(silence, 8) == CaptureResult::awaiting_quiet);
    assert(feed(first, 1) == CaptureResult::awaiting_quiet);
    assert(feed(near, 11) == CaptureResult::speech_started);
    const auto kept = cap.recorded();
    assert(std::find(kept.begin(), kept.end(), 1777) != kept.end());
    assert(feed(near, 20) == CaptureResult::speech_started);
    assert(feed(silence, 50) == CaptureResult::ready);
    // The crack of a microphone that has just opened is no part of a question.
    std::array<int16_t, QuestionCapture::kFrame> crack{};
    crack.fill(20000);
    cap.reset(QuestionCapture::Start::going_on);
    (void)feed(crack, 3);
    (void)feed(first, 1);
    assert(feed(near, 4) == CaptureResult::speech_started);
    assert(std::ranges::find(cap.recorded(), 1777) != cap.recorded().end());
    for (const auto start : {QuestionCapture::Start::going_on, QuestionCapture::Start::after_answer}) {
      cap.reset(start);
      (void)feed(crack, 12);
      assert(cap.recorded().empty() && cap.opening()[3] == 400000000U);
      assert(feed(near, 12) == CaptureResult::speech_started);
      for (const auto sample : cap.recorded()) assert(sample <= 2000);
    }
    cap.reset(QuestionCapture::Start::after_quiet);
    assert(feed(silence, 25) == CaptureResult::listening);
    assert(feed(near, 40) == CaptureResult::speech_started);
    cap.reset();
    // After a wake word the end of the name is still waited out.
    cap.reset(QuestionCapture::Start::after_quiet);
    assert(feed(near, 40) == CaptureResult::awaiting_quiet);
  }
  std::cout << "bounded question capture PASS (host-only)\n";
}
