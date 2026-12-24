// Generate actual wire requests for a 127.0.0.1-only fake HTTP service.
#include "openai_http_wire.hpp"
#include <vector>
#include <fstream>
#include <iostream>
#include <string>
using namespace stackchan::standalone::httpwire;
int main(int argc,char** argv){
 if(argc!=2)return 2;
 const std::string prefix(argv[1]);
 const std::vector<int16_t> pcm(2400,128);
 const auto wav=stackchan::standalone::speech_wav(pcm);
 auto multipart=transcription_body("gpt-transcribe",wav.size());
 auto response=responses_body("gpt-test","안녕하세요, 테스트");
 auto speech=speech_body("tts-1","alloy","로컬 테스트 답변");
 if(!multipart||!response||!speech)return 1;
 std::ofstream stt(prefix+"/stt.bin",std::ios::binary);
 stt.write(multipart->prefix.data(),multipart->prefix.size());
 stt.write(reinterpret_cast<const char*>(wav.data()),wav.size());
 stt.write(multipart->suffix.data(),multipart->suffix.size());
 std::ofstream a(prefix+"/responses.json",std::ios::binary);
 std::ofstream b(prefix+"/speech.json",std::ios::binary);
 a.write(response->data(),response->size());
 b.write(speech->data(),speech->size());
 if(!stt||!a||!b)return 3;
 std::cout<<multipart->content_type<<"\n"<<multipart->length<<"\n";
}
