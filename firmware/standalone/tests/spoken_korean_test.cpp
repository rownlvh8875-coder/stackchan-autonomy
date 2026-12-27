// SPDX-License-Identifier: MIT
#include "spoken_korean.hpp"

#undef NDEBUG
#include <cassert>

using namespace stackchan::standalone;
using speech::Ending;

int main() {
  for (const auto* text : {"아니", "아니 그게", "서울 말고", "그게 아니라.", "잠시만요", "잠깐만",
                           "시간이 몇 시였더라", "설명해 줘...", "내일 날씨는…", "그 있잖아", "저기요,"})
    assert(speech::ending(text) == Ending::unfinished);
  for (const auto* text : {"몇 시야", "저녁은 어때", "부산 날씨 알려 줄래요", "그럼 부산은?", "그게 뭐예요？",
                           "왜 그래?", "아니?", "서울 말고 부산 날씨 알려줘."})
    assert(speech::ending(text) == Ending::question);
  for (const auto* text : {"아니야.", "좋네.", "기분이 나아졌어", "잠깐만 기다려 줘도 돼."})
    assert(speech::ending(text) == Ending::statement);
  for (const auto* text : {"대한민국 수도가 어디야?", "재미있는 이야기 하나 해 줘.", "불 꺼도 될까", " 뭐 먹을래 ", "뭐?"})
    assert(speech::ending(text) == Ending::question);
  for (const auto* text : {"오늘 진짜 힘들었다.", "응", "아니야", "그건 나도 알지", "회의만 다섯 개였거든요", "좋아!"})
    assert(speech::ending(text) == Ending::statement);
  for (const auto* text : {"오늘 회의가 있었는데", "내일 비가 오면서", "그리고", "음...", "어", "회사에서", "짜장면이랑", "그러니까,", "내일은", "제가 저녁을"})
    assert(speech::ending(text) == Ending::unfinished);
  for (const auto* text : {"", " .", "서울", "hello"}) assert(speech::ending(text) == Ending::unknown);

  assert(speech::feeling("오늘 너무 힘들었어", "") == RobotFace::sad);
  assert(speech::feeling("오늘 너무 힘들었어", "그래도 끝나서 다행이에요.") == RobotFace::happy);
  assert(speech::feeling("", "우와, 정말요? 축하해요!") == RobotFace::happy);
  assert(speech::feeling("", "우와, 정말") == RobotFace::surprised);
  assert(speech::feeling("수도가 어디야", "서울이에요.") == RobotFace::neutral);
  for (const auto* text : {"안 행복해요", "기쁘지 않아요", "기분이 안 좋아요", "좋아하지 않아요",
                           "이젠 안 슬퍼", "걱정하지 마세요", "놀라지 마", "이젠 힘들지 않아"})
    assert(speech::feeling("", text) == RobotFace::neutral);
  assert(speech::feeling("오늘 힘들었어", "걱정하지 마요.") == RobotFace::sad);
  assert(speech::feeling("", "걱정했는데 이제 안 아프고 기뻐요.") == RobotFace::happy);
  assert(speech::feeling("", "오늘은 기뻐요. 어제는 기쁘지 않았어요.") == RobotFace::happy);
  assert(speech::feeling("", "우와! 안 좋은 일이 있었나요?") == RobotFace::surprised);
  assert(speech::feeling("", "오랜만에 만나서 정말 반가워요!") == RobotFace::happy);
  assert(speech::feeling("", "미안해요. 안 좋아요.") == RobotFace::sad);
}
