// SPDX-License-Identifier: MIT
// The animated robot face as a list of simple shapes. A pure function of the
// state and the time, so every picture can be checked without a display.
#pragma once

#include "robot_face.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace stackchan::standalone::face {

inline constexpr int kWidth = 320, kHeight = 240;
// The face stays above the caption rows.
inline constexpr int kFaceRows = 178;

inline constexpr uint32_t kBackground = 0x0b1022, kEye = 0xeaf6ff, kCheek = 0xff7d8f,
                          kTongue = 0xff8fa0, kTear = 0x5ec8ff, kListen = 0x4be3a4,
                          kThink = 0xffc857, kRest = 0x5f6d8c;

enum class Mood : uint8_t { asleep, calm, listening, thinking, speaking, oops, alarm };

// Only the LCD carries a brief expression into the listening pause. Never
// feed this back into the servo controller or mask an alarm/error.
class ExpressionTail {
 public:
  RobotFace show(Mood mood, RobotFace current, uint32_t now) {
    if (mood == Mood::speaking && (current == RobotFace::happy || current == RobotFace::sad ||
                                    current == RobotFace::surprised)) {
      saved_ = current;
      since_ = now;
    } else if (mood != Mood::listening && mood != Mood::calm &&
               (mood != Mood::speaking || current == RobotFace::thinking)) {
      saved_ = RobotFace::neutral;
    }
    if (now - since_ >= (saved_ == RobotFace::surprised ? 550U : 1400U))
      saved_ = RobotFace::neutral;
    if (mood == Mood::speaking && current != RobotFace::neutral) return current;
    return saved_;
  }
 private:
  RobotFace saved_ = RobotFace::neutral;
  uint32_t since_ = 0;
};

struct Scene {
  Mood mood = Mood::asleep;
  RobotFace feeling = RobotFace::neutral; // Speaking or the brief listening pause.
  uint8_t mouth = 0;                      // Loudness of the spoken sound, 0 to 100.
  bool operator==(const Scene&) const = default;
};

// A box is a rounded rectangle, an arc is a part of a ring inside its square
// and a line runs from (x, y) by (w, h). `r` is the corner radius of a box and
// the thickness of the other two. Angles are clockwise degrees from the right.
enum class Kind : uint8_t { box, arc, line };
struct Shape {
  Kind kind = Kind::box;
  int16_t x = 0, y = 0, w = 0, h = 0, r = 0, from = 0, to = 0;
  uint32_t color = kBackground;
  bool operator==(const Shape&) const = default;
  bool empty() const { return r <= 0 || (kind != Kind::line && (w <= 0 || h <= 0)); }
  // An arc here is either in the lower or in the upper half of its ring.
  int top() const {
    return kind == Kind::line ? std::min<int>(y, y + h) - r / 2 - 1 :
           kind == Kind::arc && to < 180 ? y + h / 2 : y;
  }
  int bottom() const { // One past the last row.
    return kind == Kind::line ? std::max<int>(y, y + h) + r / 2 + 2 :
           kind == Kind::arc && from > 180 ? y + h / 2 + 1 : y + h;
  }
};

struct Picture {
  // Unused shapes keep their place, so the same part of the face has the same
  // index in every picture.
  std::array<Shape, 18> shapes{};
  std::size_t count = 0;
  void put(Kind kind, int x, int y, int w, int h, int r, uint32_t color, int from = 0, int to = 0) {
    if (count == shapes.size()) return;
    const auto small = [](int v) { return static_cast<int16_t>(v); };
    shapes[count++] = {kind, small(x), small(y), small(w), small(h), small(r), small(from), small(to), color};
  }
  void box(int cx, int cy, int w, int h, int r, uint32_t color) {
    if (w <= 0 || h <= 0) return none();
    put(Kind::box, cx - w / 2, cy - h / 2, w, h, std::min({r, w / 2, h / 2}), color);
  }
  void arc(int cx, int cy, int radius, int thick, int from, int to, uint32_t color) {
    put(Kind::arc, cx - radius, cy - radius, 2 * radius, 2 * radius, thick, color, from, to);
  }
  void line(int x, int y, int dx, int dy, int thick, uint32_t color) {
    put(Kind::line, x, y, dx, dy, thick, color);
  }
  void none() { put(Kind::box, 0, 0, 0, 0, 0, kBackground); }
};

// 0 to 1000 and back within one period.
inline int wave(uint32_t t, uint32_t period, uint32_t phase = 0) {
  const uint32_t at = (t + phase) % period;
  const uint32_t half = period / 2;
  const int up = static_cast<int>((at < half ? at : period - at) * 1000 / half);
  // Smoothstep, so turning points are soft.
  return static_cast<int>(int64_t{up} * up * (3000 - 2 * up) / 1'000'000);
}

// How open the eyes are, in percent. The blinks are uneven but repeatable.
inline int eye_open(uint32_t t) {
  constexpr std::array<uint32_t, 5> starts{2600, 6900, 7200, 12100, 16800};
  constexpr uint32_t cycle = 19'000, close = 80, open = 130;
  const uint32_t at = t % cycle;
  for (const auto start : starts) {
    if (at < start || at >= start + close + open) continue;
    const uint32_t into = at - start;
    return static_cast<int>(into < close ? 100 - into * 90 / close : 10 + (into - close) * 90 / open);
  }
  return 100;
}

// Small eye movements while the robot waits.
inline int gaze(uint32_t t) {
  struct Look { uint32_t from; int x; };
  constexpr std::array<Look, 6> looks{{{0, 0}, {4200, -9}, {5600, 0}, {10'300, 9}, {11'700, 0}, {17'500, 5}}};
  constexpr uint32_t cycle = 19'000, move = 160;
  const uint32_t at = t % cycle;
  std::size_t i = looks.size() - 1;
  while (looks[i].from > at) --i;
  const int before = looks[i ? i - 1 : looks.size() - 1].x;
  const uint32_t into = at - looks[i].from;
  if (into >= move) return looks[i].x;
  return before + (looks[i].x - before) * static_cast<int>(into) / static_cast<int>(move);
}

// `t` runs from power-on, `since` from the last change of the mood.
inline Picture draw(const Scene& scene, uint32_t t, uint32_t since) {
  Picture p;
  constexpr int left = 98, right = 222, middle = 160, eye_y = 82, mouth_y = 142;
  const auto open = eye_open(t);
  const bool talking = scene.mood == Mood::speaking;
  auto feeling = scene.feeling;
  if (scene.mood == Mood::thinking) feeling = RobotFace::thinking;
  if (scene.mood == Mood::oops) feeling = RobotFace::sad;
  if (scene.mood == Mood::alarm) feeling = RobotFace::happy;

  int dx = 0, dy = 0;
  if (scene.mood == Mood::calm) dx = gaze(t);
  if (scene.mood == Mood::thinking) { dx = 16 - wave(t, 3600) * 8 / 1000; dy = -10; }
  if (scene.mood == Mood::alarm) dx = (wave(t, 240) - 500) * 12 / 1000;
  if (talking) dy = -(wave(t, 1500) * 4 / 1000);

  const int mx = middle + dx / 2, my = mouth_y + dy;
  const bool asleep = scene.mood == Mood::asleep, happy = feeling == RobotFace::happy,
             sad = feeling == RobotFace::sad, unsure = feeling == RobotFace::thinking;
  for (const int side : {-1, 1}) {
    const int cx = (side < 0 ? left : right) + dx, cy = eye_y + dy;
    if (asleep) {
      p.arc(cx, cy - 12, 26, 8, 25, 155, kEye);
    } else if (happy) {
      p.arc(cx, cy + 12, 28, 11, 200, 340, kEye);
    } else {
      int w = 48, h = 62;
      if (scene.mood == Mood::listening) { w = 54; h = 70; }
      if (sad) { w = 42; h = 46; }
      if (feeling == RobotFace::surprised) w = h = 66;
      if (unsure) { w = 46; h = side > 0 ? 40 : 54; }
      p.box(cx, cy + (sad ? 10 : 0), w, std::max(6, h * open / 100), 33, kEye);
    }
    if (sad) p.line(cx + side * 24, cy - 20, -side * 38, -12, 8, kEye); // Low on the outside.
    else if (unsure && side > 0) p.line(cx - 20, cy - 32, 40, -8, 8, kEye); // One raised brow.
    else p.none();
  }

  for (const int side : {-1, 1}) {
    if (happy) p.box((side < 0 ? left - 36 : right + 36) + dx, mouth_y - 18, 32, 16, 8, kCheek);
    else p.none();
  }

  // Mouth: its shape, a flat upper lip and the tongue.
  const int level = talking ? std::min<int>(scene.mouth, 100) : 40 + wave(t, 480) * 40 / 1000;
  if (happy) {
    const int h = 34 + level * 26 / 100, tongue = 5 + level * 9 / 100;
    p.box(mx, my, 72, h, 32, kEye);
    p.box(mx, my - h / 2 + 5, 84, 14, 1, kBackground);
    p.box(mx, my + h / 2 - 4 - tongue / 2, 34, tongue, 8, kTongue);
  } else if (talking && (level >= 12 || feeling == RobotFace::surprised)) {
    const bool round = feeling == RobotFace::surprised;
    const int w = (round ? 32 : 54) - level * 8 / 100, h = (round ? 26 : 12) + level * 28 / 100;
    p.box(mx, my, w, h, 20, kEye);
    p.none();
    p.box(mx, my + h / 2 - 3 - h / 8, w / 2, h > 24 ? h / 4 : 0, 8, kTongue);
  } else {
    if (scene.mood == Mood::listening) p.box(mx, my, 24, 12 + wave(t, 1400) * 4 / 1000, 8, kEye);
    else if (unsure) p.box(mx + 6, my, 30, 8, 4, kEye);
    else if (sad) p.arc(mx, my + 26, 26, 8, 218, 322, kEye);
    else if (asleep) p.arc(mx, my - 8, 13, 6, 25, 155, kEye);
    else p.arc(mx, my - 20, 28, 8, 28, 152, kEye);
    p.none();
    p.none();
  }

  // A tear falls once after bad news.
  if (sad && since < 2400) p.box(left - 16, eye_y + 42 + static_cast<int>(since * 34 / 2400), 10, 15, 5, kTear);
  else p.none();

  // Activity marks between the mouth and the caption.
  constexpr int marks_y = 171;
  for (int i = 0; i < 5; ++i) {
    if (scene.mood == Mood::listening) {
      constexpr std::array<uint32_t, 5> period{620, 480, 560, 440, 680};
      const int h = 4 + wave(t, period[static_cast<std::size_t>(i)], static_cast<uint32_t>(i) * 130) * 10 / 1000;
      p.box(middle + (i - 2) * 14, marks_y, 6, h, 3, kListen);
    } else if (scene.mood == Mood::thinking && i > 0 && i < 4) {
      const bool lit = since / 300 % 4 >= static_cast<uint32_t>(i);
      p.box(middle + (i - 2) * 18, marks_y, lit ? 10 : 6, lit ? 10 : 6, 5, lit ? kThink : kRest);
    } else p.none();
  }
  return p;
}

struct Rows { int first = 0, end = 0; };
struct Dirty { std::array<Rows, 3> bands{}; std::size_t count = 0; };

// Rows that differ between two pictures, joined where they nearly touch.
inline Dirty changed_rows(const Picture& a, const Picture& b) {
  std::array<bool, kHeight> rows{};
  const auto mark = [&](const Shape& shape) {
    if (shape.empty()) return;
    for (int y = std::max(shape.top(), 0); y < std::min(shape.bottom(), kHeight); ++y)
      rows[static_cast<std::size_t>(y)] = true;
  };
  for (std::size_t i = 0; i < a.shapes.size(); ++i) {
    if (a.shapes[i] == b.shapes[i]) continue;
    mark(a.shapes[i]);
    mark(b.shapes[i]);
  }
  Dirty dirty;
  for (int y = 0; y < kHeight; ++y) {
    if (!rows[static_cast<std::size_t>(y)]) continue;
    if (dirty.count && (y - dirty.bands[dirty.count - 1].end < 12 || dirty.count == dirty.bands.size()))
      dirty.bands[dirty.count - 1].end = y + 1;
    else
      dirty.bands[dirty.count++] = {y, y + 1};
  }
  return dirty;
}

} // namespace stackchan::standalone::face
