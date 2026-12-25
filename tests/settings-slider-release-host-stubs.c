/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What Settings' widgets.c and libkeiland's ui.c and widgets.c need and
 * settings-slider-release-host-test.c does not use: untyped stubs that
 * return 0 (the test draws only sliders).
 */

#include <stddef.h>

static _Alignas(16) char gesture_blob[4096];
static _Alignas(16) char theme_blob[4096];

void *kl_gesture_create(void) { return gesture_blob; }
const void *kl_theme_default(void) { return theme_blob; }
const char *kl_tr(const char *s) { return s; }
char se_pages[1];

int keiui_text_touch_drag_begin(void) { return 0; }
int keiui_text_touch_edge(void) { return 0; }
int keiui_text_touch_hold(void) { return 0; }
int keiui_text_touch_long_press(void) { return 0; }
int kl_canvas_clip_pop(void) { return 0; }
int kl_canvas_clip_push(void) { return 0; }
int kl_canvas_init(void) { return 0; }
int kl_canvas_logical(void) { return 0; }
int kl_canvas_mask(void) { return 0; }
int kl_canvas_release(void) { return 0; }
int kl_canvas_ring(void) { return 0; }
int kl_canvas_round(void) { return 0; }
int kl_canvas_round_border(void) { return 0; }
int kl_card(void) { return 0; }
unsigned kl_color_mix(void) { return 0; }
int kl_field(void) { return 0; }
int kl_gesture_cancel(void) { return 0; }
int kl_gesture_destroy(void) { return 0; }
int kl_gesture_down(void) { return 0; }
int kl_gesture_drag_offset(void) { return 0; }
int kl_gesture_motion(void) { return 0; }
int kl_gesture_next(void) { return 0; }
int kl_gesture_up(void) { return 0; }
int kl_header(void) { return 0; }
int kl_icon_draw(void) { return 0; }
unsigned kl_key_character(void) { return 0; }
int kl_mark_raster(void) { return 0; }
int kl_row(void) { return 0; }
int kl_scroll_axis(void) { return 0; }
int kl_scroll_axis_stop(void) { return 0; }
int kl_scroll_cancel(void) { return 0; }
int kl_scroll_drag(void) { return 0; }
int kl_scroll_fling(void) { return 0; }
int kl_scroll_init(void) { return 0; }
int kl_scroll_move_to(void) { return 0; }
int kl_scroll_press(void) { return 0; }
int kl_scroll_release(void) { return 0; }
int kl_scroll_step(void) { return 0; }
int kl_scroll_wheel(void) { return 0; }
int kl_text_center(void) { return 0; }
int kl_text_draw(void) { return 0; }
int kl_text_touch_drag(void) { return 0; }
int kl_text_touch_drag_end(void) { return 0; }
int kl_text_touch_draw_handles(void) { return 0; }
int kl_text_touch_init(void) { return 0; }
int kl_text_touch_tap(void) { return 0; }
int kl_text_width(void) { return 0; }
unsigned kl_theme_choose(void) { return 0; }
unsigned kl_theme_follow(void) { return 0; }
int se_named(void) { return 0; }
int se_ui_hit(void) { return 0; }
