// SPDX-License-Identifier: MIT
#include "lan_voice.hpp"
#include <cassert>
using namespace stackchan::standalone;
using namespace stackchan::standalone::lan::voice;

struct Talk {
  size_t left = 2750;
  bool waiting = false;
  LiveTalk::Turn turn() const { return waiting ? LiveTalk::Turn::waiting : LiveTalk::Turn::done; }
  size_t buffered() const { return left; }
  size_t read(std::span<int16_t> dest) {
    auto n = std::min(left, dest.size());
    std::fill_n(dest.data(), n, 123);
    left -= n;
    return n;
  }
  std::string heard() { return "질문"; }
  std::string said() { return "답변"; }
};
struct Sink {
  std::array<int16_t, 128> scratch{};
  size_t written = 0;
  bool done = false;
  std::span<int16_t> block() { return scratch; }
  bool audio(std::span<const int16_t> pcm) {
    assert(pcm.back()==123);
    written += pcm.size();
    return true;
  }
  bool finish(size_t n, uint32_t ms, std::string_view heard, std::string_view said) {
    assert(written==n && ms==30 && heard=="질문" && said=="답변");
    done = true;
    return true;
  }
};

int main() {
  // The packet boundary almost never coincides with the 10 ms filter boundary.
  for (size_t length : {size_t{2400}, size_t{48'240}, max_question}) {
    std::vector<int16_t> original(length), buffer(length), expected(length*2/3);
    for (size_t i=0;i<length;++i) original[i]=int16_t((i*997)%60000-30000);
    StreamingPcm24To16 reference;
    for (size_t i=0;i<length;i+=240)
      assert(reference.process(std::span(original).subspan(i,240),std::span(expected).subspan(i*2/3,160)));
    LocalQuestion input(buffer);
    assert(!input.advance(length+1));
    for (size_t i=0;i<length;) {
      assert(input.complete().empty());
      const auto n=std::min(max_frame/2,length-i);
      std::copy_n(original.begin()+i,n,buffer.begin()+i);
      i+=n;
      assert(input.advance(i));
    }
    assert(std::ranges::equal(input.complete(),expected));
  }
  std::vector<int16_t> silent(2400,64);
  LocalQuestion quiet(silent);
  assert(quiet.advance(2400) && quiet.complete().empty());
  assert(!quiet.advance(2399));
  const auto json = isolated_setup("gemini-live");
  assert(json.starts_with("{\"setup\":") && json.ends_with("}}}}"));
  assert(json.find("functionDeclarations")==std::string::npos);
  assert(json.find("사흘")!=std::string::npos && json.find("3일")!=std::string::npos);
  assert(json.find("나흘은 4일")!=std::string::npos);
  assert(json.find("outputAudioTranscription")!=std::string::npos);
  assert(livewire::setup("gemini-live","Puck","prompt","[]").ends_with("\"tools\":[{\"functionDeclarations\":[]}]}}"));
  Request request;
  std::array<uint8_t,9> data{'Q'};
  put(data.data()+1,1000);
  put(data.data()+5,2400);
  assert(request.parse(data,1000) && !request.echo);
  assert(!request.parse(data,1013) && !request.parse(data,987));
  data[0]='E';
  assert(request.parse(data,1000) && request.echo);
  put(data.data()+5,max_question);
  assert(request.parse(data,1000));
  for (const uint32_t bad : {0u,1200u,2399u,2401u,192240u,0xffffffffu}) {
    put(data.data()+5,bad);
    assert(!request.parse(data,1000));
  }
  put(data.data()+5,2400);
  data[0]='S';
  assert(!request.parse(data,1000)); // Late length must be initially zero.
  put(data.data()+5,0);
  assert(request.parse(data,1000) && request.synthesizing && !request.echo);
  std::array<uint8_t,4> size{};
  assert(!request.length(size));
  put(size.data(),24000);
  assert(request.length(size) && request.samples == 24000);
  assert(!request.length(size));
  put(data.data()+5,24000);
  data[0]='Q';
  assert(request.parse(data,1000) && !request.synthesizing && !request.length(size));
  data[0]='B';
  for (unsigned n : {0u,1u,21u,0xffffffffu}) {
    put(data.data()+5,n);
    assert(!request.parse(data,1000));
  }
  put(data.data()+5,8);
  assert(request.parse(data,1000) && request.turns==8 && request.synthesizing);
  assert(request.length(size));
  put(data.data()+5,20);
  assert(request.parse(data,1000) && request.turns==20 && request.synthesizing);
  assert(series_spacing_ms(8)==0 && series_spacing_ms(20)*15>60000);
  assert(series_deadline_ms(8)==120000 && series_deadline_ms(20)==240000);
  uint64_t now = 0;
  bool available = true, permitted = true;
  auto wait = [&](uint64_t earliest) {
    return wait_ready(earliest, [&]{return now;}, [&]{now+=10;}, [&]{return permitted;},
                      [&]{return available;}, [&]{return now>=40;});
  };
  assert(wait(0) && now==40);
  assert(wait(4200) && now==4200);
  available=false;
  assert(!wait(5000) && now==4200);
  available=true;
  permitted=false;
  assert(!wait(0));
  permitted=true;
  assert(!wait(24000) && now==4200+ready_timeout_ms);
  data[0]='Z';
  assert(!request.parse(data,1000));
  assert(!request.parse(std::span(data).first<7>(),1000));
  auto check = [](Talk talk, Error expected, bool allowed=true) {
    Sink sink;
    uint64_t now = 30;
    auto result = answer(talk,sink,0,[&]{ return now; },[&]{now+=100;},[&]{return allowed;});
    assert(result==expected);
    assert(sink.done==(expected==Error::ok));
  };
  check({},Error::ok);
  check({max_answer},Error::ok);
  check({max_answer+1},Error::short_answer);
  check({0},Error::short_answer);
  check({0,true},Error::offline);
  check({},Error::offline,false);
}
