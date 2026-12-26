// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>

struct lv_obj_t;
struct lv_display_t;
struct lv_event_t;
struct lv_font_t {};
struct lv_color_t { uint32_t value; };
struct lv_layer_t;
using lv_opa_t = uint8_t;
inline constexpr lv_opa_t LV_OPA_COVER = 255;
struct lv_point_t { int32_t x, y; };
enum lv_text_align_t { LV_TEXT_ALIGN_LEFT, LV_TEXT_ALIGN_CENTER, LV_TEXT_ALIGN_RIGHT };
inline constexpr unsigned LV_PART_MAIN = 0;
struct lv_area_t { int32_t x1, y1, x2, y2; };
enum lv_color_format_t { LV_COLOR_FORMAT_RGB565 };
enum lv_display_render_mode_t { LV_DISPLAY_RENDER_MODE_PARTIAL };
enum lv_event_code_t { LV_EVENT_INVALIDATE_AREA, LV_EVENT_DRAW_MAIN_END };
struct lv_draw_rect_dsc_t { lv_color_t bg_color; int32_t radius; };
struct lv_draw_arc_dsc_t {
  lv_color_t color;
  int32_t width, start_angle, end_angle;
  lv_point_t center;
  uint16_t radius;
  uint8_t rounded;
};
struct lv_draw_line_dsc_t { lv_color_t color; int32_t width; lv_point_t p1, p2; uint8_t round_start, round_end; };
struct lv_draw_label_dsc_t { const char* text; const lv_font_t* font; lv_color_t color; lv_text_align_t align; };
enum lv_align_t { LV_ALIGN_TOP_MID, LV_ALIGN_CENTER, LV_ALIGN_BOTTOM_MID };
enum lv_result_t { LV_RESULT_INVALID, LV_RESULT_OK };
extern "C" {
bool lv_is_initialized();
void lv_init();
void lv_deinit();
lv_display_t* lv_display_create(int32_t, int32_t);
void lv_display_set_user_data(lv_display_t*, void*);
void* lv_display_get_user_data(lv_display_t*);
void lv_display_set_color_format(lv_display_t*, lv_color_format_t);
void lv_display_set_buffers_with_stride(lv_display_t*, void*, void*, uint32_t, uint32_t,
                                        lv_display_render_mode_t);
void lv_display_set_flush_cb(lv_display_t*, void (*)(lv_display_t*, const lv_area_t*, uint8_t*));
void lv_display_add_event_cb(lv_display_t*, void (*)(lv_event_t*), lv_event_code_t, void*);
uint32_t lv_display_get_event_count(lv_display_t*);
void* lv_event_get_param(lv_event_t*);
lv_obj_t* lv_display_get_screen_active(lv_display_t*);
void lv_obj_invalidate(lv_obj_t*);
lv_result_t lv_obj_invalidate_area(const lv_obj_t*, const lv_area_t*);
void lv_refr_now(lv_display_t*);
void lv_draw_sw_rgb565_swap(void*, uint32_t);
void lv_display_flush_ready(lv_display_t*);
void lv_display_delete(lv_display_t*);
lv_obj_t* lv_obj_create(lv_obj_t*);
lv_obj_t* lv_label_create(lv_obj_t*);
void lv_obj_delete(lv_obj_t*);
void lv_obj_set_size(lv_obj_t*, int32_t, int32_t);
void lv_obj_center(lv_obj_t*);
void lv_obj_align(lv_obj_t*, lv_align_t, int32_t, int32_t);
void lv_label_set_text(lv_obj_t*, const char*);
void lv_label_set_text_static(lv_obj_t*, const char*);
lv_color_t lv_color_hex(uint32_t);
void lv_obj_set_style_bg_color(lv_obj_t*, lv_color_t, unsigned);
void lv_obj_set_style_border_width(lv_obj_t*, int32_t, unsigned);
void lv_obj_set_style_bg_opa(lv_obj_t*, lv_opa_t, unsigned);
void lv_obj_set_style_text_color(lv_obj_t*, lv_color_t, unsigned);
void lv_obj_remove_style_all(lv_obj_t*);
void lv_obj_add_event_cb(lv_obj_t*, void (*)(lv_event_t*), lv_event_code_t, void*);
void* lv_event_get_user_data(lv_event_t*);
lv_layer_t* lv_event_get_layer(lv_event_t*);
void lv_draw_rect_dsc_init(lv_draw_rect_dsc_t*);
void lv_draw_arc_dsc_init(lv_draw_arc_dsc_t*);
void lv_draw_line_dsc_init(lv_draw_line_dsc_t*);
void lv_draw_label_dsc_init(lv_draw_label_dsc_t*);
void lv_draw_rect(lv_layer_t*, const lv_draw_rect_dsc_t*, const lv_area_t*);
void lv_draw_arc(lv_layer_t*, const lv_draw_arc_dsc_t*);
void lv_draw_line(lv_layer_t*, const lv_draw_line_dsc_t*);
void lv_draw_label(lv_layer_t*, const lv_draw_label_dsc_t*, const lv_area_t*);
}
