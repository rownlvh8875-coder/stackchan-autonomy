// Offline cJSON response-schema fixture, no HTTP requests.
#include "k151_voice_decode.hpp"
#include <cJSON.h>
#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <vector>
using stackchan::standalone::K151VoiceDecoder;
using stackchan::standalone::K151RealtimeSpeechExchange;
void test_realtime_transport();
static std::span<const uint8_t> bytes(const std::string& text){
 return {reinterpret_cast<const uint8_t*>(text.data()),text.size()};
}

static void realtime_speech() {
 using Speech = K151RealtimeSpeechExchange;
 constexpr auto session = R"({"type":"session.created","session":{"type":"realtime"}})";
 constexpr auto conversation = R"({"event_id":"event_a","type":"conversation.created","conversation":{}})";
 constexpr auto response = R"({"type":"response.created","response":{"id":"resp_a","status":"in_progress","metadata":{"stackchan":"speech"},"audio":{"output":{"format":{"type":"audio/pcm","rate":24000}}}}})";
 constexpr auto delta = R"({"type":"response.output_audio.delta","response_id":"resp_a","item_id":"msg_a","output_index":0,"content_index":0,"delta":"AID/fw=="})";
 constexpr auto audio_done = R"({"type":"response.output_audio.done","response_id":"resp_a","item_id":"msg_a","output_index":0,"content_index":0})";
 constexpr auto done = R"({"type":"response.done","response":{"id":"resp_a","status":"completed","status_details":null}})";
 const auto begin = [&](Speech& speech) {
  assert(speech.take_pcm().empty());
  assert(speech.accept(bytes(session)) && speech.state() == Speech::State::ready);
  assert(speech.begin_response());
  assert(speech.accept(bytes(response)));
 };
 Speech speech;
 const auto request = Speech::response_request("marin", "답변 \"인용\"");
 assert(request && request->find(R"("type":"response.create")") != std::string::npos);
 auto* json = cJSON_Parse(request->c_str());
 assert(json);
 cJSON_Delete(json);
 assert(request->find(R"("conversation":"none")") != std::string::npos);
 assert(request->find(R"("rate":24000)") != std::string::npos);
 assert(request->find(R"(답변 \"인용\")") != std::string::npos);
 assert(request->find(R"("tool_choice":"none")") != std::string::npos);
 assert(!Speech::response_request("", "답변"));
 assert(!Speech::response_request("marin", std::string(301, 'a')));

 begin(speech);
 assert(speech.accept(bytes(R"({"type":"response.output_audio_transcript.delta","delta":"답변"})")));
 assert(speech.accept(bytes(delta)) && speech.take_pcm().empty());
 assert(speech.accept(bytes(audio_done)) && speech.take_pcm().empty());
 assert(speech.accept(bytes(done)) && speech.state() == Speech::State::complete);
 const std::vector<uint8_t> expected{0, 128, 255, 127};
 assert(speech.take_pcm() == expected && speech.take_pcm().empty());

 for (const auto invalid : {
     R"({"type":"response.output_audio.delta","response_id":"resp_b","item_id":"msg_a","output_index":0,"content_index":0,"delta":"AA=="})",
     R"({"type":"response.output_audio.delta","response_id":"resp_a","item_id":"msg_a","output_index":0,"content_index":0,"delta":"AB=="})",
     R"({"type":"response.output_audio.delta","response_id":"resp_a","item_id":"msg_a","output_index":1,"content_index":0,"delta":"AA=="})",
     R"({"type":"response.output_audio.done","response_id":"resp_a","item_id":"msg_b","output_index":0,"content_index":0})",
     R"({"type":"response.done","response":{"id":"resp_a","status":"incomplete"}})",
     R"({"type":"error"})", conversation, response, done}) {
  Speech failed;
  begin(failed);
  assert(failed.accept(bytes(delta)));
  assert(!failed.accept(bytes(invalid)) && failed.state() == Speech::State::failed);
  assert(!failed.accept(bytes(audio_done)) && failed.take_pcm().empty());
 }
 Speech premature;
 assert(!premature.begin_response());
 assert(!premature.accept(bytes(delta)) && premature.take_pcm().empty());
 Speech early_conversation;
 assert(!early_conversation.accept(bytes(conversation)));
 Speech duplicate_conversation;
 assert(duplicate_conversation.accept(bytes(session)));
 assert(duplicate_conversation.accept(bytes(conversation)));
 assert(duplicate_conversation.state() == Speech::State::ready);
 assert(duplicate_conversation.begin_response());
 assert(!duplicate_conversation.accept(bytes(conversation)));
 assert(duplicate_conversation.state() == Speech::State::failed);
 for (const auto invalid : {
     R"({"type":"conversation.created","conversation":[]})",
     R"({"type":"conversation.created","conversation":{"id":5}})",
     R"({"type":"conversation.created","conversation":{"object":"realtime.session"}})",
     R"({"type":"conversation.created","conversation":{"id":"a","id":"b"}})"}) {
  Speech failed;
  assert(failed.accept(bytes(session)) && failed.begin_response());
  assert(!failed.accept(bytes(invalid)) && failed.state() == Speech::State::failed);
  assert(failed.take_pcm().empty());
 }
 Speech too_large;
 begin(too_large);
 assert(!too_large.accept(bytes(std::string(Speech::kMaxEventBytes + 1, ' '))));
 Speech over_cap;
 begin(over_cap);
 const auto large_delta = std::string(
     R"({"type":"response.output_audio.delta","response_id":"resp_a","item_id":"msg_a","output_index":0,"content_index":0,"delta":")")
     + std::string(30'000, 'A') + "\"}";
 for (int i = 0; i < 42; ++i) assert(over_cap.accept(bytes(large_delta)));
 assert(!over_cap.accept(bytes(large_delta)) && over_cap.take_pcm().empty());
 Speech odd;
 begin(odd);
 assert(odd.accept(bytes(R"({"type":"response.output_audio.delta","response_id":"resp_a","item_id":"msg_a","output_index":0,"content_index":0,"delta":"AA=="})")));
 assert(!odd.accept(bytes(audio_done)) && odd.take_pcm().empty());
}

static void realtime_audio_format() {
 using Speech = K151RealtimeSpeechExchange;
 constexpr auto pcm_session = R"({"type":"session.created","session":{"type":"realtime","audio":{"output":{"format":{"type":"audio/pcm","rate":24000}}}}})";
 const std::string response_prefix = R"({"type":"response.created","response":{"id":"resp_a","status":"in_progress","metadata":{"stackchan":"speech"})";
 const auto begin = [](Speech& speech, const std::string& session) {
  assert(speech.accept(bytes(session)) && speech.begin_response());
 };

 for (const auto session : {
     R"({"type":"session.created","session":{"type":"realtime"}})",
     R"({"type":"session.created","session":{"type":"realtime","audio":{"output":{"format":{"type":"audio/pcmu"}}}}})",
     R"({"type":"session.created","session":{"type":"realtime","audio":{"output":{"format":{"type":"audio/pcm","rate":24000,"rate":16000}}}}})"}) {
  Speech speech;
  begin(speech, session);
  assert(!speech.accept(bytes(response_prefix + "}}")) && speech.take_pcm().empty());
 }

 for (const auto audio : {
     R"(,"audio":[])",
     R"(,"audio":{},"audio":{})",
     R"(,"audio":{"output":{"format":{"type":"audio/pcmu"}}})",
     R"(,"audio":{"output":{"format":{"type":"audio/pcm","rate":16000}}})"}) {
  Speech speech;
  begin(speech, pcm_session);
  assert(!speech.accept(bytes(response_prefix + audio + "}}")) && speech.take_pcm().empty());
 }

 Speech terminal_conflict;
 begin(terminal_conflict, pcm_session);
 assert(terminal_conflict.accept(bytes(response_prefix + R"(,"audio":{"output":{"voice":"marin"}}}})")));
 assert(terminal_conflict.accept(bytes(R"({"type":"response.output_audio.delta","response_id":"resp_a","item_id":"msg_a","output_index":0,"content_index":0,"delta":"AID/fw=="})")));
 assert(terminal_conflict.accept(bytes(R"({"type":"response.output_audio.done","response_id":"resp_a","item_id":"msg_a","output_index":0,"content_index":0})")));
 assert(!terminal_conflict.accept(bytes(R"({"type":"response.done","response":{"id":"resp_a","status":"completed","audio":{"output":{"format":{"type":"audio/pcma"}}}}})")));
 assert(terminal_conflict.take_pcm().empty());
}

static void compact_speech() {
 using Speech = K151RealtimeSpeechExchange;
 const auto request = Speech::response_request("marin", "답변", true);
 assert(request && request->find(R"("format":{"type":"audio/pcmu"},"voice":"marin")") != std::string::npos);
 constexpr auto session = R"({"type":"session.created","session":{"type":"realtime","audio":{"output":{"format":{"type":"audio/pcm","rate":24000}}}}})";
 const std::string head = R"({"type":"response.created","response":{"id":"resp_a","status":"in_progress","metadata":{"stackchan":"speech"})";
 const std::string pcmu = head + R"(,"audio":{"output":{"format":{"type":"audio/pcmu"}}}}})";
 for (const auto& other : {head + "}}", head + R"(,"audio":{"output":{"format":{"type":"audio/pcm","rate":24000}}}}})"}) {
  Speech speech(true); // Never play one format as the other.
  assert(speech.accept(bytes(session)) && speech.begin_response() && !speech.accept(bytes(other)));
 }
 Speech speech(true);
 assert(speech.accept(bytes(session)) && speech.begin_response() && speech.accept(bytes(pcmu)));
 // Largest negative, largest positive and silence: an odd byte count is fine here.
 assert(speech.accept(bytes(R"({"type":"response.output_audio.delta","response_id":"resp_a","item_id":"msg_a","output_index":0,"content_index":0,"delta":"AID/"})")));
 assert(speech.accept(bytes(R"({"type":"response.output_audio.done","response_id":"resp_a","item_id":"msg_a","output_index":0,"content_index":0})")));
 assert(speech.accept(bytes(R"({"type":"response.done","response":{"id":"resp_a","status":"completed","audio":{"output":{"format":{"type":"audio/pcmu"}}}}})")));
 std::vector<int16_t> pcm;
 assert(K151VoiceDecoder::speech_pcm(speech.take_pcm(), pcm));
 assert((pcm == std::vector<int16_t>{-32124, -10708, 10708, 32124, 21416, 10708, 0, 0, 0}));
}

static void agent_replies() {
 using stackchan::standalone::AgentReply;
 using stackchan::standalone::AgentMemoryAction;
 const auto wrap = [](const std::string& items) {
  return R"({"status":"completed","error":null,"output":[)" + items + "]}";
 };
 const auto message = [](std::string text) {
  std::string quoted;
  for (char c : text) { if (c == '"' || c == '\\') quoted += '\\'; quoted += c; }
  return R"({"type":"message","role":"assistant","phase":"final_answer","content":[{"type":"output_text","text":")" + quoted + R"(","annotations":[{"type":"url_citation","url":"https://a.kr"}]}]})";
 };
 const std::string search = R"({"type":"web_search_call","status":"completed","action":{"type":"search"}},)";
 const std::string plan = R"({"type":"message","role":"assistant","phase":"commentary","content":[{"type":"output_text","text":"찾는 중"}]},)";
 const std::string turn = R"({"speech":"맑아요.","face":"sad","memory":{"action":"forget","text":"","number":3},"timer":{"action":"set","seconds":180},"volume":8,"end_conversation":true})";
 AgentReply reply;
 assert(K151VoiceDecoder::agent_reply(bytes(wrap(plan + search + search + message(turn))), reply));
 assert(reply.speech == "맑아요." && reply.action == AgentMemoryAction::forget &&
        reply.note_number == 3 && reply.end_conversation && reply.face == stackchan::standalone::RobotFace::sad &&
        reply.timer == stackchan::standalone::AgentTimerAction::set && reply.timer_seconds == 180 && reply.volume == 8);
 assert(K151VoiceDecoder::agent_reply(bytes(wrap(message("그냥 문장입니다."))), reply));
 assert(reply.speech == "그냥 문장입니다." && reply.action == AgentMemoryAction::none);
 assert(K151VoiceDecoder::agent_reply(bytes(wrap(R"({"type":"message","role":"assistant","content":[{"type":"refusal","refusal":"no"}]})")), reply) && !reply.speech.empty());
 for (const auto& bad : {
      wrap(""), wrap(search.substr(0, search.size() - 1)), wrap(message(turn) + "," + message(turn)),
      wrap(R"({"type":"function_call","name":"danger"},)" + message(turn)),
      wrap(message(R"({"speech":"a"})")), wrap(message(R"({"speech":"a","memory":{)")),
      wrap(message(R"({"speech":"a","face":"happy","memory":{"action":"format","text":"","number":0},"timer":{"action":"none","seconds":0},"volume":0,"end_conversation":false})")),
      wrap(message(R"({"speech":"a","face":"angry","memory":{"action":"none","text":"","number":0},"timer":{"action":"none","seconds":0},"volume":0,"end_conversation":false})")),
      wrap(message(R"({"speech":"a","face":"happy","memory":{"action":"none","text":"","number":0},"timer":{"action":"start","seconds":9},"volume":0,"end_conversation":false})")),
      wrap(message(R"({"speech":"a","face":"happy","memory":{"action":"none","text":"","number":0},"end_conversation":false})")),
      wrap(message(R"({"speech":"a","face":"happy","memory":{"action":"none","text":"","number":0},"timer":{"action":"none","seconds":0},"end_conversation":false})")),
      wrap(message(R"({"speech":"a","speech":"b","face":"happy","memory":{"action":"none","text":"","number":0},"timer":{"action":"none","seconds":0},"volume":0,"end_conversation":false})")),
      std::string(R"({"status":"incomplete","output":[]})"), std::string(40, '[')}) {
  assert(!K151VoiceDecoder::agent_reply(bytes(bad), reply));
 }
 // An out-of-range number never selects a note.
 assert(K151VoiceDecoder::agent_reply(bytes(wrap(message(R"({"speech":"a","face":"happy","memory":{"action":"forget","text":"","number":-1e9},"timer":{"action":"set","seconds":1e12},"volume":1e9,"end_conversation":false})"))), reply) && reply.note_number == 0 && reply.timer == stackchan::standalone::AgentTimerAction::set && reply.timer_seconds == 0 && reply.volume == 255);
}

int main(){
 compact_speech();
 std::string answer;
 assert(K151VoiceDecoder::transcription(bytes(R"({"text":"안녕하세요"})"),answer));
 assert(answer=="안녕하세요");
 assert(!K151VoiceDecoder::transcription(bytes(R"({"text":"a","text":"b"})"),answer));
 assert(!K151VoiceDecoder::transcription(bytes(R"({"text":"abc\u0000bad"})"),answer));
 assert(!K151VoiceDecoder::transcription(bytes(R"({"text":5})"),answer));
 assert(!K151VoiceDecoder::transcription(bytes(R"({"text":"ok","error":{"code":"bad"}})"),answer));
 assert(K151VoiceDecoder::response_text(bytes(R"({"status":"completed","error":null,"output":[{"type":"reasoning","summary":[]},{"type":"message","role":"assistant","content":[{"type":"output_text","text":"안녕"},{"type":"output_text","text":"하세요"}]}]})"),answer));
 assert(answer=="안녕하세요");
 assert(!K151VoiceDecoder::response_text(bytes(R"({"status":"incomplete","output":[]})"),answer));
 assert(!K151VoiceDecoder::response_text(bytes(R"({"status":"completed","output":[{"type":"function_call","name":"danger"}]})"),answer));
 assert(!K151VoiceDecoder::response_text(bytes(R"({"status":"completed","status":"completed","output":[]})"),answer));
 assert(!K151VoiceDecoder::response_text(bytes(R"({"status":"completed","output":[{"type":"message","role":"assistant","content":[{"type":"refusal","refusal":"no"}]}]})"),answer));
 std::vector<int16_t> pcm;
 std::array<uint8_t,4> sample{0,128,255,127};
 assert(K151VoiceDecoder::speech_pcm(sample,pcm));
 assert(pcm.size()==2&&pcm[0]==-32768&&pcm[1]==32767);
 const std::array<uint8_t,3> odd{1,2,3};
 assert(!K151VoiceDecoder::speech_pcm(odd,pcm)&&pcm.empty());
 agent_replies();
 realtime_speech();
 realtime_audio_format();
 test_realtime_transport();
 std::cout<<"cJSON response decoding PASS\n";
}
