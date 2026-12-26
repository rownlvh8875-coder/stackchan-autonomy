// SPDX-License-Identifier: MIT
#include "k151_face_screen.hpp"

#include "k151_lcd_panel.hpp"
#include "mouth_level.hpp"
#include "turn_trace.hpp"

#include <cstdio>
#include <ctime>
#include <span>
#include <esp_timer.h>

extern "C" {
extern const lv_font_t k151_ui_font_19;
extern const lv_font_t k151_ui_font_13;
}

namespace stackchan::standalone {
namespace {
constexpr int kCaptionTop = 188, kCaptionHeight = 26, kHintTop = 218, kHintHeight = 18;
constexpr int kClockTop = 8, kClockHeight = 18;
static_assert(face::kFaceRows <= kCaptionTop);
constexpr const char* kStopHint = "누르면 멈추고, 다시 누르면 켜져요";

constexpr uint32_t pack(K151VoiceStatus status, uint32_t wait, RobotFace face) {
  return static_cast<uint32_t>(status) | static_cast<uint32_t>(face) << 8U | wait << 12U;
}

uint32_t now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

void copy(std::span<char> to, const char* from) {
  std::snprintf(to.data(), to.size(), "%s", from ? from : "");
}

void text(lv_layer_t* layer, const char* words, const lv_font_t& font, uint32_t color, lv_text_align_t align,
          int top, int height) {
  if (!*words) return;
  lv_draw_label_dsc_t label;
  lv_draw_label_dsc_init(&label);
  label.text = words;
  label.font = &font;
  label.color = lv_color_hex(color);
  label.align = align;
  const lv_area_t area{10, top, face::kWidth - 11, top + height - 1};
  lv_draw_label(layer, &label, &area);
}

void draw_shape(lv_layer_t* layer, const face::Shape& shape) {
  const auto color = lv_color_hex(shape.color);
  switch (shape.kind) {
    case face::Kind::box: {
      lv_draw_rect_dsc_t rect;
      lv_draw_rect_dsc_init(&rect);
      rect.bg_color = color;
      rect.radius = shape.r;
      const lv_area_t area{shape.x, shape.y, shape.x + shape.w - 1, shape.y + shape.h - 1};
      lv_draw_rect(layer, &rect, &area);
      break;
    }
    case face::Kind::arc: {
      lv_draw_arc_dsc_t arc;
      lv_draw_arc_dsc_init(&arc);
      arc.color = color;
      arc.width = shape.r;
      arc.rounded = 1;
      arc.start_angle = shape.from;
      arc.end_angle = shape.to;
      arc.center = {shape.x + shape.w / 2, shape.y + shape.h / 2};
      arc.radius = static_cast<uint16_t>(shape.w / 2);
      lv_draw_arc(layer, &arc);
      break;
    }
    case face::Kind::line: {
      lv_draw_line_dsc_t line;
      lv_draw_line_dsc_init(&line);
      line.color = color;
      line.width = shape.r;
      line.round_start = line.round_end = 1;
      line.p1 = {shape.x, shape.y};
      line.p2 = {shape.x + shape.w, shape.y + shape.h};
      lv_draw_line(layer, &line);
      break;
    }
  }
}
} // namespace

const char* K151FaceScreen::caption(K151VoiceStatus status) {
  switch (status) {
    case K151VoiceStatus::connecting: return "와이파이 연결 중";
    case K151VoiceStatus::synchronizing_time: return "시계 맞추는 중";
    case K151VoiceStatus::starting_audio: return "들을 준비 하는 중";
    case K151VoiceStatus::listening: return "“자비스” 하고 불러 주세요";
    case K151VoiceStatus::awaiting_quiet: return "네, 잠깐만요";
    case K151VoiceStatus::question: return "말씀하세요";
    case K151VoiceStatus::recording: return "듣고 있어요";
    case K151VoiceStatus::follow_up: return "이어서 말씀하셔도 돼요";
    case K151VoiceStatus::transcribing: return "알아듣는 중";
    case K151VoiceStatus::generating: return "생각하는 중";
    case K151VoiceStatus::synthesizing: return "말할 준비 하는 중";
    case K151VoiceStatus::playing: return "";
    case K151VoiceStatus::returning: return "";
    case K151VoiceStatus::alarm: return "시간이 됐어요!";
    case K151VoiceStatus::looking: return "사진 한 장 찍을게요";
    case K151VoiceStatus::no_question: return "못 들었어요. 다시 불러 주세요";
    case K151VoiceStatus::turn_failed: return "답을 못 했어요. 다시 불러 주세요";
    case K151VoiceStatus::budget_wait: return "잠깐 쉬는 중";
    case K151VoiceStatus::checking_budget: return "이전 기록 확인 중";
    case K151VoiceStatus::budget_verified: return "이전 기록을 확인했어요";
    case K151VoiceStatus::trial_finished: return "시험이 끝났어요";
    case K151VoiceStatus::reboot_ready: return "전원을 껐다가 다시 켜 주세요";
  }
  return nullptr;
}

face::Mood K151FaceScreen::mood(K151VoiceStatus status) {
  using face::Mood;
  switch (status) {
    case K151VoiceStatus::connecting:
    case K151VoiceStatus::synchronizing_time:
    case K151VoiceStatus::starting_audio:
    case K151VoiceStatus::checking_budget:
    case K151VoiceStatus::budget_wait: return Mood::asleep;
    case K151VoiceStatus::awaiting_quiet:
    case K151VoiceStatus::question:
    case K151VoiceStatus::recording:
    case K151VoiceStatus::looking:
    case K151VoiceStatus::follow_up: return Mood::listening;
    case K151VoiceStatus::transcribing:
    case K151VoiceStatus::generating:
    case K151VoiceStatus::synthesizing: return Mood::thinking;
    case K151VoiceStatus::playing: return Mood::speaking;
    case K151VoiceStatus::alarm: return Mood::alarm;
    case K151VoiceStatus::turn_failed: return Mood::oops;
    default: return Mood::calm;
  }
}

bool K151FaceScreen::create(K151LcdPanel& panel) {
  if (canvas_) return panel_ == &panel;
  auto* screen = lv_display_get_screen_active(panel.display());
  canvas_ = screen ? lv_obj_create(screen) : nullptr;
  if (!canvas_) return false;
  panel_ = &panel;
  lv_obj_remove_style_all(canvas_);
  lv_obj_set_size(canvas_, face::kWidth, face::kHeight);
  lv_obj_align(canvas_, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(canvas_, lv_color_hex(face::kBackground), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(canvas_, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_add_event_cb(canvas_, on_draw, LV_EVENT_DRAW_MAIN_END, this);
  return true;
}

void K151FaceScreen::on_draw(lv_event_t* event) {
  const auto& self = *static_cast<const K151FaceScreen*>(lv_event_get_user_data(event));
  auto* layer = lv_event_get_layer(event);
  for (const auto& shape : self.picture_.shapes)
    if (!shape.empty()) draw_shape(layer, shape);
  text(layer, self.caption_.data(), k151_ui_font_19, face::kEye, LV_TEXT_ALIGN_CENTER, kCaptionTop, kCaptionHeight);
  text(layer, self.hint_.data(), k151_ui_font_13, face::kRest, LV_TEXT_ALIGN_CENTER, kHintTop, kHintHeight);
  text(layer, self.clock_.data(), k151_ui_font_13, face::kRest, LV_TEXT_ALIGN_RIGHT, kClockTop, kClockHeight);
}

void K151FaceScreen::read_clock() {
  const auto now = std::time(nullptr);
  if (now < 1'700'000'000) return copy(clock_, ""); // The clock is not set yet.
  const auto local = static_cast<uint64_t>(now) + 9U * 3600U; // Korea, like the agent.
  std::snprintf(clock_.data(), clock_.size(), "%u:%02u", static_cast<unsigned>(local / 3600 % 24),
                static_cast<unsigned>(local / 60 % 60));
}

bool K151FaceScreen::draw_all() { return panel_->present_now() && !stop_.load(); }

bool K151FaceScreen::step(uint32_t now) {
  if (stop_.load()) return false;
  const auto wanted = wanted_.load();
  const bool saved = saved_.load(), first = shown_ == UINT32_MAX;
  const bool words = first || wanted != shown_ || saved != shown_saved_;
  const auto status = static_cast<K151VoiceStatus>(wanted & 0xffU);
  if (first || mood(status) != scene_.mood) mood_since_ms_ = now;
  scene_ = {mood(status), expression_.show(mood(status), static_cast<RobotFace>(wanted >> 8U & 0xfU), now),
            status == K151VoiceStatus::playing ? MouthLevel::read() : uint8_t{0}};
  shown_ = wanted;
  shown_saved_ = saved;
  if (words) {
    if (const auto wait = wanted >> 12U)
      std::snprintf(caption_.data(), caption_.size(), "%s %lu초", caption(status), static_cast<unsigned long>(wait));
    else copy(caption_, caption(status));
    copy(hint_, saved ? "설정을 로봇에 저장했어요" : kStopHint);
  }
  const auto clock = clock_;
  read_clock();
  const auto next = face::draw(scene_, now, now - mood_since_ms_);
  const auto dirty = face::changed_rows(picture_, next);
  picture_ = next;
  if (first) return draw_all();
  for (std::size_t i = 0; i < dirty.count; ++i)
    if (!panel_->present_rows(static_cast<unsigned>(dirty.bands[i].first), static_cast<unsigned>(dirty.bands[i].end)))
      return false;
  if (clock != clock_ && !panel_->present_rows(kClockTop, kClockTop + kClockHeight)) return false;
  return !words || panel_->present_rows(kCaptionTop, face::kHeight);
}

bool K151FaceScreen::task_step(void* self) {
  auto& screen = *static_cast<K151FaceScreen*>(self);
  const auto started = now_ms();
  if (screen.step(started)) {
    // Counted only while a question is handled, so a finished report stays the same.
    if (screen.scene_.mood != face::Mood::thinking && screen.scene_.mood != face::Mood::speaking) return true;
    const auto took = now_ms() - started;
    TurnTrace::add(TurnTrace::Part::face_frames, 1);
    if (took > TurnTrace::read()[static_cast<std::size_t>(TurnTrace::Part::face_slowest_ms)])
      TurnTrace::set(TurnTrace::Part::face_slowest_ms, took);
    return true;
  }
  screen.failed_.store(true);
  return false;
}

bool K151FaceScreen::show(K151LcdPanel& panel, K151VoiceStatus status, uint32_t wait, RobotFace face) {
  if (stop_.load() || failed_.load() || !caption(status)) return false;
  wanted_.store(pack(status, wait, face));
  if (task_.running()) return panel_ == &panel;
  if (!create(panel)) return false;
  if (!step(now_ms())) return false;
  // Without the task every change is still drawn here, only without movement.
  (void)task_.start(task_step, this);
  return true;
}

bool K151FaceScreen::notice(K151LcdPanel& panel, face::Mood mood, const char* caption, const char* hint) {
  if (stop_.load() || !task_.stop() || !create(panel)) return false;
  scene_ = {mood, RobotFace::neutral, 0};
  copy(caption_, caption);
  copy(hint_, hint);
  read_clock();
  picture_ = face::draw(scene_, 0, 0);
  shown_ = UINT32_MAX; // The next status draws the whole screen again.
  return draw_all();
}

bool K151FaceScreen::close() {
  if (!task_.stop()) return false;
  if (canvas_ && panel_ && panel_->display()) lv_obj_delete(canvas_);
  canvas_ = nullptr;
  panel_ = nullptr;
  shown_ = UINT32_MAX;
  return true;
}

} // namespace stackchan::standalone
