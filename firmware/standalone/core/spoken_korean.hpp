// SPDX-License-Identifier: MIT
// Small rules for spoken Korean: is the speaker done, and which face fits the
// words. Used on transcripts on the robot itself. A wrong guess only changes a
// short wait or a drawing.
#pragma once

#include "robot_face.hpp"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>
#include <utility>

namespace stackchan::standalone::speech {

enum class Ending : uint8_t { unknown, question, statement, unfinished };

inline Ending ending(std::string_view heard) {
  const auto ends = [&](std::initializer_list<std::string_view> list) {
    for (const auto part : list)
      if (heard.ends_with(part)) return true;
    return false;
  };
  bool asks = false, paused = false;
  unsigned dots = 0;
  while (!heard.empty() && (static_cast<uint8_t>(heard.back()) <= 0x20 || heard.back() == '.' ||
                            heard.back() == '?' || heard.back() == '!' || heard.back() == ',')) {
    asks |= heard.back() == '?';
    paused |= heard.back() == ',';
    dots += heard.back() == '.';
    heard.remove_suffix(1);
  }
  if (heard.empty()) return Ending::unknown;
  if (asks || heard.ends_with("？")) return Ending::question;
  if (dots >= 2 || ends({"…", "~", "，"})) return Ending::unfinished;
  const auto space = heard.rfind(' ');
  const auto last = space == heard.npos ? heard : heard.substr(space + 1);
  for (const std::string_view word : {"음", "어", "아", "그", "저", "이제", "그니까", "그러니까", "그리고", "그래서",
                                      "그런데", "근데", "그러면", "그럼", "혹시", "약간", "막", "뭐", "뭐지"})
    if (last == word) return Ending::unfinished;
  // A repair marker or a request for a moment often precedes the
  // replacement. Do not classify "아니" by its final syllable alone.
  for (const std::string_view word : {"아니", "그게", "저기요", "잠깐", "잠깐만", "잠깐만요", "잠시만",
                                      "잠시만요", "있잖아", "있잖아요", "말하자면"})
    if (last == word) return Ending::unfinished;
  if (ends({"말고", "말고요", "게 아니라", "이 아니라", "가 아니라", "였더라", "이었더라"}))
    return Ending::unfinished;
  if (paused || ends({"는데", "은데", "인데", "한데", "던데", "니까", "지만", "려고", "면서", "해서", "아서", "어서",
                      "라서", "다가", "으면", "하면", "하고", "이고", "이랑", "에서", "한테", "까지", "부터", "보다", "은", "는", "을",
                      "를"}))
    return Ending::unfinished;
  if (ends({"까", "까요", "줘", "줘요", "주세요", "줄래", "줄래요", "나요", "니", "냐", "을래", "할래",
            "몇 시야", "몇시야", "어때", "어때요", "어디야", "뭐예요"})) return Ending::question;
  if (ends({"다", "요", "죠", "지", "네", "어", "아", "야", "해", "워", "응", "자", "음", "군", "래", "돼", "와", "마"}))
    return Ending::statement;
  return Ending::unknown;
}

// Keep a negated expression from setting the face. Match the nearby
// particle only, never a negation belonging to the following clause.
inline bool negated(std::string_view text, std::size_t at, std::size_t length) {
  const auto before = text.substr(0, at);
  if (before == "안 " || before.ends_with(" 안 ") || before == "안" || before.ends_with(" 안")) return true;
  auto tail = text.substr(at + length);
  for (const std::string_view stem : {"하지", "지"}) {
    if (!tail.starts_with(stem)) continue;
    tail.remove_prefix(stem.size());
    while (tail.starts_with(" ")) tail.remove_prefix(1);
    return tail.starts_with("않") || tail.starts_with("마") || tail.starts_with("말");
  }
  return false;
}

// The latest words decide, so the face changes while the robot speaks. Until
// then it answers the owner's mood.
inline RobotFace feeling(std::string_view heard, std::string_view said) {
  using Word = std::pair<std::string_view, RobotFace>;
  constexpr Word words[]{
      {"속상", RobotFace::sad}, {"힘드", RobotFace::sad}, {"힘들", RobotFace::sad}, {"고생", RobotFace::sad},
      {"아쉽", RobotFace::sad}, {"아쉬", RobotFace::sad}, {"슬프", RobotFace::sad}, {"슬퍼", RobotFace::sad},
      {"걱정", RobotFace::sad}, {"미안", RobotFace::sad}, {"죄송", RobotFace::sad}, {"안타깝", RobotFace::sad},
      {"아프", RobotFace::sad}, {"지치", RobotFace::sad}, {"축하", RobotFace::happy}, {"좋아요", RobotFace::happy},
      {"좋네", RobotFace::happy}, {"좋죠", RobotFace::happy}, {"좋겠", RobotFace::happy}, {"최고", RobotFace::happy},
      {"재밌", RobotFace::happy}, {"재미있", RobotFace::happy}, {"신나", RobotFace::happy}, {"신났", RobotFace::happy},
      {"하하", RobotFace::happy}, {"헤헤", RobotFace::happy}, {"히히", RobotFace::happy}, {"행복", RobotFace::happy},
      {"반가", RobotFace::happy}, {"다행", RobotFace::happy}, {"기뻐", RobotFace::happy}, {"기쁘", RobotFace::happy},
      {"잘됐", RobotFace::happy}, {"멋지", RobotFace::happy}, {"멋진", RobotFace::happy}, {"맛있", RobotFace::happy},
      {"고마", RobotFace::happy}, {"사랑", RobotFace::happy}, {"우와", RobotFace::surprised},
      {"와,", RobotFace::surprised}, {"와!", RobotFace::surprised}, {"헉", RobotFace::surprised},
      {"세상에", RobotFace::surprised}, {"놀라", RobotFace::surprised}, {"깜짝", RobotFace::surprised},
      {"글쎄", RobotFace::thinking}, {"모르겠", RobotFace::thinking}, {"잘 몰라", RobotFace::thinking}};
  const auto latest = [&](std::string_view text) {
    std::size_t at = 0;
    auto face = RobotFace::neutral;
    for (const auto& [word, shows] : words) {
      for (auto found = text.rfind(word); found != text.npos && (face == RobotFace::neutral || found > at);) {
        if (negated(text, found, word.size())) {
          if (!found) break;
          found = text.rfind(word, found - 1);
          continue;
        }
        at = found;
        face = shows;
        break;
      }
    }
    return face;
  };
  const auto spoken = latest(said);
  return spoken != RobotFace::neutral ? spoken : latest(heard);
}

} // namespace stackchan::standalone::speech
