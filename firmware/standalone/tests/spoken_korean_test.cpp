// SPDX-License-Identifier: MIT
#include "spoken_korean.hpp"

#undef NDEBUG
#include <cassert>

using namespace stackchan::standalone;
using speech::Ending;

int main() {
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
}
