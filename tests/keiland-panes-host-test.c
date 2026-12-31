/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for userland/desktop/panes/panes.c linked with libkeiland's real
 * canvas, theme, scroll, gesture, and widget input code (ui.c, widgets.c).
 *
 * Covers layout widths across all five desktop apps, mouse dragging and edge
 * cases, touch gestures and scrolling handoff, keyboard focus and resizing,
 * live/guide frame counts and damage areas, partial vs full pixel identity in
 * light/dark and opaque/glass looks, and the NULL-ui path via pn_feed.
 */

#include "userland/desktop/panes/panes.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Marks unused parameters in host stubs. */
#define UNUSED_PARAMETER(name) ((void)(name))

/* Widget ids used in the simulated host frames. */
#define TEST_ID_PANES		0xfd00U
#define TEST_ID_LEFT_BTN	100U
#define TEST_ID_RIGHT_BTN	200U
#define TEST_ID_ROW		300U
#define TEST_ID_SCROLL		400U

/* Standard test canvas dimensions for interaction and pixel checks. */
#define TEST_CANVAS_W		1180
#define TEST_CANVAS_H		400

/*
 * Simulated desktop frame holding a canvas, pixel buffer, kl_ui, style,
 * optional scroll, and panes state.
 */
struct test_scene {
	struct pn_panes panes;
	struct kl_ui *ui;
	struct kl_canvas canvas;
	struct kl_style style;
	struct kl_scroll scroll;
	uint32_t *pixels;
	int width;
	int height;
	int gap;
	int normal[PN_PANES_MAX];
	unsigned shown;
	int glass;
	int has_scroll;
	int has_buttons;
	unsigned row_states[8];
};

/* Tracks total checks and failures across all test groups. */
static unsigned test_checks;
static unsigned test_failures;

/* Appearance returned by the host kl_appearance_get stub for light/dark checks. */
static unsigned test_appearance = KL_APPEARANCE_LIGHT;

static void check(const char *name, int condition);
static int clamp_percent(int width, int percent, int low, int high);
static int scene_init(struct test_scene *scene, const struct pn_spec *specs, unsigned count, int main_least, int width, int height, int gap, const int *normal, unsigned shown, int with_ui);
static void scene_release(struct test_scene *scene);
static void scene_paint(struct test_scene *scene, struct kl_canvas *canvas, struct kl_ui *ui, int update_layout);
static int scene_frame(struct test_scene *scene, uint64_t now_us);
static struct kl_window_event make_motion(double x, double y, uint64_t time_us);
static struct kl_window_event make_button(uint32_t code, int pressed, double x, double y, uint64_t time_us);
static struct kl_window_event make_leave(uint64_t time_us);
static struct kl_window_event make_focus(int focused, uint64_t time_us);
static struct kl_window_event make_key(uint32_t code, int pressed, unsigned modifiers, uint64_t time_us);
static struct kl_window_event make_axis(unsigned kind, double dx, double dy, uint64_t time_us);
static struct kl_window_event make_touch_down(int32_t id, double x, double y, uint64_t time_us);
static struct kl_window_event make_touch_motion(int32_t id, double x, double y, uint64_t time_us);
static struct kl_window_event make_touch_up(int32_t id, uint64_t time_us);
static struct kl_window_event make_touch_cancel(uint64_t time_us);
static unsigned feed_window_event(struct test_scene *scene, const struct kl_window_event *ev, unsigned scale);
static int parts_cover_band(const struct kl_rect *parts, unsigned count, int center_x, int y, int height);
static long parts_total_area(const struct kl_rect *parts, unsigned count);
static void test_group1_widths(void);
static void test_group2_mouse(void);
static void test_group3_touch(void);
static void test_group4_keyboard(void);
static void test_group5_perf_and_guide(void);
static void test_group6_pixels(void);
static void test_group7_null_ui(void);
static void test_group8_cursor(void);

/*
 * Host stub reporting the appearance chosen by the current test case.
 */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	UNUSED_PARAMETER(appearance);

	/* Reports the active test appearance (light or dark). */
	return test_appearance;
}

/*
 * Runs all eight host test groups for panes.c.
 */
int
main(void)
{
	/* Runs every group in order. */
	test_group1_widths();
	test_group2_mouse();
	test_group3_touch();
	test_group4_keyboard();
	test_group5_perf_and_guide();
	test_group6_pixels();
	test_group7_null_ui();
	test_group8_cursor();

	/* Prints summary and final PASS/FAIL line. */
	printf("keiland-panes-host-test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("keiland-panes-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded: all checks passed. */
	printf("keiland-panes-host-test: PASS\n");
	return 0;
}

/* Records one check outcome and reports failures immediately. */
static void
check(
	const char *name,
	int condition)
{
	/* Counts checks and reports any failure with its label. */
	test_checks++;
	if (condition)
		return;
	test_failures++;
	printf("FAIL: %s\n", name);
}

/* Computes a clamped percentage default width as Music, Photos, and Phone do. */
static int
clamp_percent(
	int width,
	int percent,
	int low,
	int high)
{
	int value;

	/* Computes width * percent / 100 and clamps into [low, high]. */
	value = (width * percent) / 100;
	if (value < low)
		value = low;
	if (value > high)
		value = high;

	/* Reports the default pane width. */
	return value;
}

/* Allocates and initializes a simulated scene with optional kl_ui and canvas. */
static int
scene_init(
	struct test_scene *scene,
	const struct pn_spec *specs,
	unsigned count,
	int main_least,
	int width,
	int height,
	int gap,
	const int *normal,
	unsigned shown,
	int with_ui)
{
	unsigned index;
	int error;

	/* Zeroes the scene and configures dimensions. */
	memset(scene, 0, sizeof(*scene));
	scene->width = width;
	scene->height = height;
	scene->gap = gap;
	scene->shown = shown;
	for (index = 0U; index < count; index++)
		scene->normal[index] = normal[index];

	/* Initializes the panes component. */
	error = pn_init(&scene->panes, specs, count, main_least, TEST_ID_PANES);
	if (error != 0)
		return error;

	/* Allocates the pixel buffer and initializes the CPU canvas. */
	scene->pixels = calloc((size_t)width * (size_t)height, sizeof(scene->pixels[0]));
	if (scene->pixels == NULL)
		return ENOMEM;
	error = kl_canvas_init(&scene->canvas, scene->pixels, (size_t)width, width, height);
	if (error != 0) {
		free(scene->pixels);
		scene->pixels = NULL;
		return error;
	}

	/* Initializes the vertical scroll used by touch tests. */
	error = kl_scroll_init(&scene->scroll, KL_SCROLL_Y);
	if (error != 0) {
		kl_canvas_release(&scene->canvas);
		free(scene->pixels);
		scene->pixels = NULL;
		return error;
	}
	kl_scroll_set_size(&scene->scroll, 300.0, 2000.0, 300.0, (double)height);

	/* Creates kl_ui when requested. */
	if (with_ui) {
		scene->ui = kl_ui_create();
		if (scene->ui == NULL) {
			kl_scroll_release(&scene->scroll);
			kl_canvas_release(&scene->canvas);
			free(scene->pixels);
			scene->pixels = NULL;
			return ENOMEM;
		}
	}

	/* Configures the drawing style from the active theme. */
	scene->style.canvas = &scene->canvas;
	scene->style.text = NULL;
	scene->style.theme = kl_theme_default();
	scene->style.glass = scene->glass;

	/* Succeeded: scene is ready. */
	return 0;
}

/* Releases resources allocated by scene_init. */
static void
scene_release(
	struct test_scene *scene)
{
	/* Frees kl_ui, scroll, canvas, and pixel buffer. */
	if (scene->ui != NULL)
		kl_ui_destroy(scene->ui);
	kl_scroll_release(&scene->scroll);
	kl_canvas_release(&scene->canvas);
	free(scene->pixels);
	memset(scene, 0, sizeof(*scene));
}

/* Paints cards, optional widgets/rows/scroll, pn_handle, and pn_over onto canvas. */
static void
scene_paint(
	struct test_scene *scene,
	struct kl_canvas *canvas,
	struct kl_ui *ui,
	int update_layout)
{
	struct kl_style style;
	struct kl_rect full;
	struct kl_rect left_card;
	struct kl_rect right_card;
	struct kl_rect main_card;
	struct kl_rect gap_rect;
	struct kl_rect btn_rect;
	struct kl_rect row_rect;
	int w0;
	int w1;
	int left_x;
	int right_x;
	unsigned row;

	/* Refreshes layout when requested (once per frame in production apps). */
	if (update_layout)
		pn_layout(&scene->panes, scene->width, scene->gap, scene->normal, scene->shown);

	/* Builds the style for this canvas and current appearance. */
	style.canvas = canvas;
	style.text = NULL;
	style.theme = kl_theme_default();
	style.glass = scene->glass;

	/* Paints the background (clear for glass look, theme ground for opaque look). */
	full.x = 0;
	full.y = 0;
	full.width = scene->width;
	full.height = scene->height;
	if (scene->glass) {
		kl_canvas_clear(canvas);
	} else {
		kl_canvas_fill(canvas, &full, style.theme->ground_top);
	}

	/* Computes card rectangles for 1-pane (left or right) or 2-pane (left+left or right+left). */
	w0 = pn_width(&scene->panes, 0U);
	w1 = pn_width(&scene->panes, 1U);
	if (scene->panes.count == 1U && scene->panes.specs[0].side == PN_LEFT) {
		left_card.x = 0;
		left_card.y = 0;
		left_card.width = w0;
		left_card.height = scene->height;
		if (w0 > 0)
			kl_canvas_round(canvas, (float)left_card.x, (float)left_card.y, (float)left_card.width, (float)left_card.height, 16.0f, style.theme->panel);

		/* Registers rows inside the left pane when kl_ui is active. */
		if (ui != NULL && w0 > 0) {
			if (scene->has_buttons) {
				btn_rect.x = 12;
				btn_rect.y = 12;
				btn_rect.width = 40;
				btn_rect.height = 32;
				(void)kl_icon_button(ui, &style, TEST_ID_LEFT_BTN, 0U, &btn_rect, KL_ICON_HOME, 16, 0U);
			}
			for (row = 0U; row < 8U; row++) {
				row_rect.x = 0;
				row_rect.y = 60 + (int)row * 36;
				row_rect.width = w0;
				row_rect.height = 34;
				scene->row_states[row] = kl_ui_hit(ui, TEST_ID_ROW, row, &row_rect);
			}
			if (scene->has_scroll)
				kl_ui_scroll_region(ui, TEST_ID_SCROLL, &left_card, &scene->scroll);
		}

		/* Records gap 0 after left pane (preserving Tab order: left -> gap -> right). */
		if (w0 > 0) {
			gap_rect.x = w0;
			gap_rect.y = 0;
			gap_rect.width = scene->gap;
			gap_rect.height = scene->height;
			pn_handle(&scene->panes, ui, &style, 0U, &gap_rect);
		}

		/* Main content card and optional right-side button for Tab order checks. */
		main_card.x = w0 + (w0 > 0 ? scene->gap : 0);
		main_card.y = 0;
		main_card.width = scene->width - main_card.x;
		main_card.height = scene->height;
		if (main_card.width > 0)
			kl_canvas_round(canvas, (float)main_card.x, (float)main_card.y, (float)main_card.width, (float)main_card.height, 16.0f, style.theme->panel);
		if (ui != NULL && scene->has_buttons && main_card.width > 60) {
			btn_rect.x = main_card.x + 16;
			btn_rect.y = 12;
			btn_rect.width = 40;
			btn_rect.height = 32;
			(void)kl_icon_button(ui, &style, TEST_ID_RIGHT_BTN, 0U, &btn_rect, KL_ICON_SEARCH, 16, 0U);
		}
	} else if (scene->panes.count == 2U && scene->panes.specs[0].side == PN_LEFT) {
		/* Two left-hand panes (Mail layout: folders, gap 0, messages, gap 1, reader). */
		left_x = 0;
		if (w0 > 0) {
			left_card.x = left_x;
			left_card.y = 0;
			left_card.width = w0;
			left_card.height = scene->height;
			kl_canvas_round(canvas, (float)left_card.x, (float)left_card.y, (float)left_card.width, (float)left_card.height, 16.0f, style.theme->panel);
			if (ui != NULL) {
				for (row = 0U; row < 8U; row++) {
					row_rect.x = 0;
					row_rect.y = 60 + (int)row * 36;
					row_rect.width = w0;
					row_rect.height = 34;
					scene->row_states[row] = kl_ui_hit(ui, TEST_ID_ROW, row, &row_rect);
				}
				if (scene->has_scroll)
					kl_ui_scroll_region(ui, TEST_ID_SCROLL, &left_card, &scene->scroll);
			}
			gap_rect.x = left_x + w0;
			gap_rect.y = 0;
			gap_rect.width = scene->gap;
			gap_rect.height = scene->height;
			pn_handle(&scene->panes, ui, &style, 0U, &gap_rect);
			left_x += w0 + scene->gap;
		}
		if (w1 > 0) {
			right_card.x = left_x;
			right_card.y = 0;
			right_card.width = w1;
			right_card.height = scene->height;
			kl_canvas_round(canvas, (float)right_card.x, (float)right_card.y, (float)right_card.width, (float)right_card.height, 16.0f, style.theme->panel);
			gap_rect.x = left_x + w1;
			gap_rect.y = 0;
			gap_rect.width = scene->gap;
			gap_rect.height = scene->height;
			pn_handle(&scene->panes, ui, &style, 1U, &gap_rect);
			left_x += w1 + scene->gap;
		}
		main_card.x = left_x;
		main_card.y = 0;
		main_card.width = scene->width - left_x;
		main_card.height = scene->height;
		if (main_card.width > 0)
			kl_canvas_round(canvas, (float)main_card.x, (float)main_card.y, (float)main_card.width, (float)main_card.height, 16.0f, style.theme->panel);
	} else {
		/* Right-hand pane (index 0, PN_RIGHT) with optional left-hand pane (index 1, PN_LEFT). */
		left_x = 0;
		if (scene->panes.count == 2U && w1 > 0) {
			left_card.x = 0;
			left_card.y = 0;
			left_card.width = w1;
			left_card.height = scene->height;
			kl_canvas_round(canvas, (float)left_card.x, (float)left_card.y, (float)left_card.width, (float)left_card.height, 16.0f, style.theme->panel);
			gap_rect.x = w1;
			gap_rect.y = 0;
			gap_rect.width = scene->gap;
			gap_rect.height = scene->height;
			pn_handle(&scene->panes, ui, &style, 1U, &gap_rect);
			left_x = w1 + scene->gap;
		}
		right_x = scene->width;
		if (w0 > 0)
			right_x = scene->width - w0 - scene->gap;
		main_card.x = left_x;
		main_card.y = 0;
		main_card.width = right_x - left_x;
		main_card.height = scene->height;
		if (main_card.width > 0)
			kl_canvas_round(canvas, (float)main_card.x, (float)main_card.y, (float)main_card.width, (float)main_card.height, 16.0f, style.theme->panel);
		if (w0 > 0) {
			gap_rect.x = scene->width - w0 - scene->gap;
			gap_rect.y = 0;
			gap_rect.width = scene->gap;
			gap_rect.height = scene->height;
			pn_handle(&scene->panes, ui, &style, 0U, &gap_rect);
			right_card.x = scene->width - w0;
			right_card.y = 0;
			right_card.width = w0;
			right_card.height = scene->height;
			kl_canvas_round(canvas, (float)right_card.x, (float)right_card.y, (float)right_card.width, (float)right_card.height, 16.0f, style.theme->panel);
		}
	}

	/* Draws the pane indicators on top of everything else. */
	pn_over(&scene->panes, &style);
}

/* Draws one complete frame of scene and returns kl_ui_end's moving flag (0 if ui is NULL). */
static int
scene_frame(
	struct test_scene *scene,
	uint64_t now_us)
{
	int moving;

	/* Begins the kl_ui frame, paints the scene, and ends the kl_ui frame. */
	moving = 0;
	if (scene->ui != NULL)
		kl_ui_begin(scene->ui, now_us);
	scene_paint(scene, &scene->canvas, scene->ui, 1);
	if (scene->ui != NULL)
		moving = kl_ui_end(scene->ui, now_us);

	/* Reports whether kl_ui requested another animation frame. */
	return moving;
}

/* Builds a KL_WINDOW_MOTION event. */
static struct kl_window_event
make_motion(
	double x,
	double y,
	uint64_t time_us)
{
	struct kl_window_event ev;

	/* Fills motion coordinates and arrival timestamp. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_MOTION;
	ev.x = x;
	ev.y = y;
	ev.time_us = time_us;
	ev.arrival_us = time_us;
	return ev;
}

/* Builds a KL_WINDOW_BUTTON event. */
static struct kl_window_event
make_button(
	uint32_t code,
	int pressed,
	double x,
	double y,
	uint64_t time_us)
{
	struct kl_window_event ev;

	/* Fills button code, state, coordinates, and arrival timestamp. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_BUTTON;
	ev.code = code;
	ev.pressed = pressed;
	ev.x = x;
	ev.y = y;
	ev.time_us = time_us;
	ev.arrival_us = time_us;
	return ev;
}

/* Builds a KL_WINDOW_LEAVE event. */
static struct kl_window_event
make_leave(
	uint64_t time_us)
{
	struct kl_window_event ev;

	/* Fills leave kind and timestamp. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_LEAVE;
	ev.arrival_us = time_us;
	return ev;
}

/* Builds a KL_WINDOW_FOCUS event. */
static struct kl_window_event
make_focus(
	int focused,
	uint64_t time_us)
{
	struct kl_window_event ev;

	/* Fills focus state and timestamp. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_FOCUS;
	ev.pressed = focused;
	ev.arrival_us = time_us;
	return ev;
}

/* Builds a KL_WINDOW_KEY event. */
static struct kl_window_event
make_key(
	uint32_t code,
	int pressed,
	unsigned modifiers,
	uint64_t time_us)
{
	struct kl_window_event ev;

	/* Fills key code, state, modifiers, and timestamp. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_KEY;
	ev.code = code;
	ev.pressed = pressed;
	ev.modifiers = modifiers;
	ev.arrival_us = time_us;
	return ev;
}

/* Builds a KL_WINDOW_AXIS or KL_WINDOW_AXIS_STOP event. */
static struct kl_window_event
make_axis(
	unsigned kind,
	double dx,
	double dy,
	uint64_t time_us)
{
	struct kl_window_event ev;

	/* Fills scroll axis fields. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = kind;
	ev.dx = dx;
	ev.dy = dy;
	ev.time_us = time_us;
	ev.arrival_us = time_us;
	return ev;
}

/* Builds a KL_WINDOW_TOUCH_DOWN event. */
static struct kl_window_event
make_touch_down(
	int32_t id,
	double x,
	double y,
	uint64_t time_us)
{
	struct kl_window_event ev;

	/* Fills touch down identifier, coordinates, and timestamps. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_TOUCH_DOWN;
	ev.id = id;
	ev.x = x;
	ev.y = y;
	ev.time_us = time_us;
	ev.arrival_us = time_us;
	return ev;
}

/* Builds a KL_WINDOW_TOUCH_MOTION event. */
static struct kl_window_event
make_touch_motion(
	int32_t id,
	double x,
	double y,
	uint64_t time_us)
{
	struct kl_window_event ev;

	/* Fills touch motion identifier, coordinates, and timestamps. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_TOUCH_MOTION;
	ev.id = id;
	ev.x = x;
	ev.y = y;
	ev.time_us = time_us;
	ev.arrival_us = time_us;
	return ev;
}

/* Builds a KL_WINDOW_TOUCH_UP event. */
static struct kl_window_event
make_touch_up(
	int32_t id,
	uint64_t time_us)
{
	struct kl_window_event ev;

	/* Fills touch up identifier and timestamps. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_TOUCH_UP;
	ev.id = id;
	ev.time_us = time_us;
	ev.arrival_us = time_us;
	return ev;
}

/* Builds a KL_WINDOW_TOUCH_CANCEL event. */
static struct kl_window_event
make_touch_cancel(
	uint64_t time_us)
{
	struct kl_window_event ev;

	/* Fills touch cancel timestamp. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_TOUCH_CANCEL;
	ev.time_us = time_us;
	ev.arrival_us = time_us;
	return ev;
}

/* Routes one window event through pn_input first and forwards untaken events to kl_ui. */
static unsigned
feed_window_event(
	struct test_scene *scene,
	const struct kl_window_event *ev,
	unsigned scale)
{
	unsigned flags;
	double factor;
	double ux;
	double uy;

	/* Gives the panes first refusal. */
	flags = pn_input(&scene->panes, scene->ui, ev, scale);
	if ((flags & PN_TOOK) != 0U || scene->ui == NULL)
		return flags;

	/* Scales coordinates into logical units as applications do when forwarding to kl_ui. */
	if (scale == 0U)
		scale = KL_SCALE_BASE;
	factor = (double)KL_SCALE_BASE / (double)scale;
	ux = ev->x * factor;
	uy = ev->y * factor;

	/* Forwards untaken events to kl_ui in the same way desktop apps do. */
	switch (ev->kind) {
	case KL_WINDOW_MOTION:
		(void)kl_ui_pointer_motion(scene->ui, ux, uy);
		break;
	case KL_WINDOW_LEAVE:
		(void)kl_ui_pointer_leave(scene->ui);
		break;
	case KL_WINDOW_BUTTON:
		(void)kl_ui_pointer_motion(scene->ui, ux, uy);
		if (ev->code == KL_BUTTON_LEFT)
			(void)kl_ui_pointer_button(scene->ui, ev->pressed, ev->arrival_us);
		break;
	case KL_WINDOW_TOUCH_DOWN:
		(void)kl_ui_touch_down(scene->ui, ev->id, ev->time_us, ev->arrival_us, ux, uy);
		break;
	case KL_WINDOW_TOUCH_MOTION:
		(void)kl_ui_touch_motion(scene->ui, ev->id, ev->time_us, ev->arrival_us, ux, uy);
		break;
	case KL_WINDOW_TOUCH_UP:
		(void)kl_ui_touch_up(scene->ui, ev->id, ev->time_us, ev->arrival_us);
		break;
	case KL_WINDOW_TOUCH_CANCEL:
		(void)kl_ui_touch_cancel(scene->ui, ev->arrival_us);
		break;
	case KL_WINDOW_KEY:
		(void)kl_ui_key(scene->ui, ev->code, ev->pressed, ev->modifiers);
		break;
	default:
		break;
	}

	/* Reports the flags returned by pn_input. */
	return flags;
}

/* Tells whether any damage rectangle in parts covers the +-6 band at center_x. */
static int
parts_cover_band(
	const struct kl_rect *parts,
	unsigned count,
	int center_x,
	int y,
	int height)
{
	unsigned index;
	int left;
	int right;
	int bottom;

	/* Checks whether the full +-6 band fits within one of the returned parts. */
	left = center_x - 6;
	right = center_x + 6;
	bottom = y + height;
	for (index = 0U; index < count; index++) {
		if (parts[index].x <= left &&
		    parts[index].x + parts[index].width >= right &&
		    parts[index].y <= y &&
		    parts[index].y + parts[index].height >= bottom)
			return 1;
	}

	/* Band was not covered. */
	return 0;
}

/* Sums the pixel areas of all rectangles in parts. */
static long
parts_total_area(
	const struct kl_rect *parts,
	unsigned count)
{
	unsigned index;
	long area;

	/* Accumulates width * height across every damage part. */
	area = 0L;
	for (index = 0U; index < count; index++)
		area += (long)parts[index].width * (long)parts[index].height;

	/* Reports total damaged area. */
	return area;
}

/*
 * Group 1: Width layout across all five apps (300..3000), shrinking order,
 * narrow-window limits, shrink-and-restore, chosen edge values, and pn_glass.
 */
static void
test_group1_widths(void)
{
	static const struct pn_spec mail_specs[2] = {
		{ "mailer.pane.folders", PN_LEFT, 180, 360 },
		{ "mailer.pane.messages", PN_LEFT, 260, 600 }
	};
	static const struct pn_spec cal_specs[2] = {
		{ "calendar.pane.panel", PN_RIGHT, 280, 460 },
		{ "calendar.pane.calendars", PN_LEFT, 180, 320 }
	};
	static const struct pn_spec music_specs[1] = {
		{ "music.pane.albums", PN_LEFT, 180, 420 }
	};
	static const struct pn_spec photos_specs[1] = {
		{ "photos.pane.lists", PN_LEFT, 180, 400 }
	};
	static const struct pn_spec phone_specs[1] = {
		{ "phone.pane.contacts", PN_LEFT, 220, 420 }
	};
	static const struct pn_spec bad_min_max[1] = {
		{ "bad.key", PN_LEFT, 300, 200 }
	};
	static const struct pn_spec bad_side[1] = {
		{ "bad.key", 9, 100, 200 }
	};
	struct pn_panes panes;
	struct test_scene scene;
	struct kl_event kev;
	struct kl_window_event ev;
	struct kl_rect cards[4];
	struct kl_glass_panel panels[4];
	int normal[2];
	int w;
	int mode;
	int gap;
	int w0;
	int w1;
	int main_w;
	int ok;
	size_t panel_count;
	unsigned flags;

	/* pn_init rejects invalid arguments with EINVAL. */
	check("g1-init-null-panes", pn_init(NULL, music_specs, 1U, 420, 0xfd00U) == EINVAL);
	check("g1-init-null-specs", pn_init(&panes, NULL, 1U, 420, 0xfd00U) == EINVAL);
	check("g1-init-count-0", pn_init(&panes, music_specs, 0U, 420, 0xfd00U) == EINVAL);
	check("g1-init-count-3", pn_init(&panes, mail_specs, 3U, 440, 0xfd00U) == EINVAL);
	check("g1-init-min-gt-max", pn_init(&panes, bad_min_max, 1U, 400, 0xfd00U) == EINVAL);
	check("g1-init-bad-side", pn_init(&panes, bad_side, 1U, 400, 0xfd00U) == EINVAL);
	check("g1-init-neg-main", pn_init(&panes, music_specs, 1U, -1, 0xfd00U) == EINVAL);
	check("g1-init-id-wrap", pn_init(&panes, mail_specs, 2U, 440, UINT32_MAX) == EINVAL);

	/* Sweeps Mail widths 300..3000 for both glass (10) and opaque (0). */
	ok = 1;
	normal[0] = 220;
	normal[1] = 340;
	for (mode = 0; mode < 2; mode++) {
		gap = mode == 0 ? 10 : 0;
		(void)pn_init(&panes, mail_specs, 2U, 440, TEST_ID_PANES);
		for (w = 300; w <= 3000; w++) {
			pn_layout(&panes, w, gap, normal, 3U);
			w0 = pn_width(&panes, 0U);
			w1 = pn_width(&panes, 1U);
			if (w0 < 180 || w0 > 360 || w1 < 260 || w1 > 600)
				ok = 0;
			if (w >= 180 + 260 + 2 * gap && w0 + w1 + 2 * gap > w)
				ok = 0;
			if (w >= 900 && w - w0 - w1 - 2 * gap < 440)
				ok = 0;
		}
	}
	check("g1-mail-sweep-300-3000", ok);

	/* Sweeps Calendar widths 300..3000 for both glass (8) and opaque (12). */
	ok = 1;
	normal[0] = 300;
	normal[1] = 212;
	for (mode = 0; mode < 2; mode++) {
		gap = mode == 0 ? 8 : 12;
		(void)pn_init(&panes, cal_specs, 2U, 544, TEST_ID_PANES);
		for (w = 300; w <= 3000; w++) {
			pn_layout(&panes, w, gap, normal, 3U);
			w0 = pn_width(&panes, 0U);
			w1 = pn_width(&panes, 1U);
			if (w0 < 280 || w0 > 460 || w1 < 180 || w1 > 320)
				ok = 0;
			if (w >= 280 + 180 + 2 * gap && w0 + w1 + 2 * gap > w)
				ok = 0;
			main_w = w - w0 - w1 - 2 * gap;
			if (mode == 0 && w >= 1020 && main_w < 544)
				ok = 0;
			if (mode == 1 && w == 1020 && main_w != 536)
				ok = 0;
			if (mode == 1 && w >= 1028 && main_w < 544)
				ok = 0;
		}
	}
	check("g1-calendar-sweep-300-3000", ok);

	/* Sweeps Music, Photos, and Phone widths 300..3000 for both glass (8) and opaque (0). */
	ok = 1;
	for (mode = 0; mode < 2; mode++) {
		gap = mode == 0 ? 8 : 0;
		(void)pn_init(&panes, music_specs, 1U, 420, TEST_ID_PANES);
		for (w = 300; w <= 3000; w++) {
			normal[0] = clamp_percent(w, 28, 220, 300);
			pn_layout(&panes, w, gap, normal, 1U);
			w0 = pn_width(&panes, 0U);
			if (w0 < 180 || w0 > 420)
				ok = 0;
			if (w >= 180 + gap && w0 + gap > w)
				ok = 0;
			if (w >= 180 + gap + 420 && w - w0 - gap < 420)
				ok = 0;
		}

		(void)pn_init(&panes, photos_specs, 1U, 360, TEST_ID_PANES);
		for (w = 300; w <= 3000; w++) {
			normal[0] = clamp_percent(w, 24, 200, 260);
			pn_layout(&panes, w, gap, normal, 1U);
			w0 = pn_width(&panes, 0U);
			if (w0 < 180 || w0 > 400)
				ok = 0;
			if (w >= 180 + gap && w0 + gap > w)
				ok = 0;
			if (w >= 180 + gap + 360 && w - w0 - gap < 360)
				ok = 0;
		}

		(void)pn_init(&panes, phone_specs, 1U, 400, TEST_ID_PANES);
		for (w = 300; w <= 3000; w++) {
			normal[0] = clamp_percent(w, 34, 260, 340);
			pn_layout(&panes, w, gap, normal, 1U);
			w0 = pn_width(&panes, 0U);
			if (w0 < 220 || w0 > 420)
				ok = 0;
			if (w >= 220 + gap && w0 + gap > w)
				ok = 0;
			if (w >= 680 && w - w0 - gap < 400)
				ok = 0;
		}
	}
	check("g1-music-photos-phone-sweep", ok);

	/* Verifies shrinking order strictly follows specs order (Mail: folders then messages; Calendar: panel then calendars). */
	normal[0] = 220;
	normal[1] = 340;
	(void)pn_init(&panes, mail_specs, 2U, 440, TEST_ID_PANES);
	pn_layout(&panes, 1000, 10, normal, 3U);
	check("g1-mail-shrink-order", pn_width(&panes, 0U) == 200 && pn_width(&panes, 1U) == 340);

	normal[0] = 300;
	normal[1] = 212;
	(void)pn_init(&panes, cal_specs, 2U, 544, TEST_ID_PANES);
	pn_layout(&panes, 1040, 8, normal, 3U);
	check("g1-calendar-shrink-order", pn_width(&panes, 0U) == 280 && pn_width(&panes, 1U) == 200);

	/* Music at width 500: upper limit (72) < minimum (180), so End and drag do not move it. */
	normal[0] = 220;
	check("g1-music500-scene", scene_init(&scene, music_specs, 1U, 420, 500, 400, 8, normal, 1U, 1) == 0);
	(void)scene_frame(&scene, 1000ULL);
	check("g1-music500-initial", pn_width(&scene.panes, 0U) == 180);
	kl_ui_set_focus(scene.ui, TEST_ID_PANES, 0U);
	memset(&kev, 0, sizeof(kev));
	kev.kind = KL_EVENT_KEY;
	kev.code = KL_KEY_END;
	flags = pn_key(&scene.panes, scene.ui, &kev, 2000ULL);
	check("g1-music500-end-took-no-move", flags == PN_TOOK && pn_width(&scene.panes, 0U) == 180 && scene.panes.panes[0].chosen == 0);

	ev = make_button(KL_BUTTON_LEFT, 1, 184.0, 200.0, 3000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_motion(320.0, 200.0, 4000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g1-music500-drag-no-whole", flags == PN_TOOK);
	(void)scene_frame(&scene, 5000ULL);
	check("g1-music500-drag-still-180", pn_width(&scene.panes, 0U) == 180);
	ev = make_button(KL_BUTTON_LEFT, 0, 320.0, 200.0, 6000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 7000ULL);
	check("g1-music500-drag-after-release", pn_width(&scene.panes, 0U) == 180);
	scene_release(&scene);

	/* Shrinking and widening back restores chosen widths. */
	normal[0] = 220;
	normal[1] = 340;
	(void)pn_init(&panes, mail_specs, 2U, 440, TEST_ID_PANES);
	panes.panes[0].chosen = 310;
	panes.panes[1].chosen = 450;
	pn_layout(&panes, 1400, 10, normal, 3U);
	check("g1-restore-wide1", pn_width(&panes, 0U) == 310 && pn_width(&panes, 1U) == 450);
	pn_layout(&panes, 900, 10, normal, 3U);
	check("g1-restore-narrow", pn_width(&panes, 0U) == 180 && pn_width(&panes, 1U) == 260);
	pn_layout(&panes, 1400, 10, normal, 3U);
	check("g1-restore-wide2", pn_width(&panes, 0U) == 310 && pn_width(&panes, 1U) == 450);

	/* Edge values of chosen: 0, 5, 1999, -1, INT_MAX. */
	panes.panes[0].chosen = 0;
	pn_layout(&panes, 1400, 10, normal, 3U);
	check("g1-chosen-0", pn_width(&panes, 0U) == 220);
	panes.panes[0].chosen = 5;
	pn_layout(&panes, 1400, 10, normal, 3U);
	check("g1-chosen-5", pn_width(&panes, 0U) == 180);
	panes.panes[0].chosen = 1999;
	pn_layout(&panes, 1400, 10, normal, 3U);
	check("g1-chosen-1999", pn_width(&panes, 0U) == 360);
	panes.panes[0].chosen = -1;
	pn_layout(&panes, 1400, 10, normal, 3U);
	check("g1-chosen-neg1", pn_width(&panes, 0U) == 220);
	panes.panes[0].chosen = INT_MAX;
	pn_layout(&panes, 1400, 10, normal, 3U);
	check("g1-chosen-intmax", pn_width(&panes, 0U) == 220);

	/* Hidden pane and out-of-range index report 0. */
	pn_layout(&panes, 1400, 10, normal, 1U);
	check("g1-width-hidden", pn_width(&panes, 1U) == 0);
	check("g1-width-oob", pn_width(&panes, 2U) == 0);

	/* pn_glass skips empty cards and fills KL_GLASS_CARD panels up to capacity. */
	cards[0].x = 0;
	cards[0].y = 0;
	cards[0].width = 220;
	cards[0].height = 400;
	cards[1].x = 230;
	cards[1].y = 0;
	cards[1].width = 0;
	cards[1].height = 400;
	cards[2].x = 230;
	cards[2].y = 0;
	cards[2].width = 340;
	cards[2].height = -5;
	cards[3].x = 230;
	cards[3].y = 0;
	cards[3].width = 950;
	cards[3].height = 400;
	panel_count = pn_glass(cards, 4U, 16.0f, panels, 4U);
	check("g1-glass-count", panel_count == 2U);
	check("g1-glass-panel0", panels[0].x == 0 && panels[0].width == 220 && panels[0].radius == 16 && panels[0].kind == KL_GLASS_CARD);
	check("g1-glass-panel1", panels[1].x == 230 && panels[1].width == 950 && panels[1].radius == 16 && panels[1].kind == KL_GLASS_CARD);
	panel_count = pn_glass(cards, 4U, 16.0f, panels, 1U);
	check("g1-glass-capacity", panel_count == 1U);
}

/*
 * Group 2: Mouse grab/release, <4 threshold, limit clamping, Escape, focus
 * lost, missed-release press, double click, right-pane direction, HiDPI
 * scaling, pointer leave/unlit rows, pn_let_go, and outside held button.
 */
static void
test_group2_mouse(void)
{
	static const struct pn_spec mail_specs[2] = {
		{ "mailer.pane.folders", PN_LEFT, 180, 360 },
		{ "mailer.pane.messages", PN_LEFT, 260, 600 }
	};
	static const struct pn_spec cal_specs[2] = {
		{ "calendar.pane.panel", PN_RIGHT, 280, 460 },
		{ "calendar.pane.calendars", PN_LEFT, 180, 320 }
	};
	struct test_scene scene;
	struct kl_window_event ev;
	struct pn_report report;
	unsigned scales[3];
	int scale_widths[3];
	int normal[2];
	unsigned flags;
	unsigned row;
	unsigned si;
	int any_hot;
	double factor;

	/* Sets up Mail layout at 1180x400 with glass gap 10 (gap 0 center = 225). */
	normal[0] = 220;
	normal[1] = 340;
	check("g2-scene-init", scene_init(&scene, mail_specs, 2U, 440, 1180, 400, 10, normal, 3U, 1) == 0);
	(void)scene_frame(&scene, 1000ULL);

	/* 1) Grab and drag right by 50 -> 270; report emitted on release. */
	ev = make_button(KL_BUTTON_LEFT, 1, 225.0, 200.0, 2000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g2-grab-flags", flags == (PN_TOOK | PN_PART));
	ev = make_motion(275.0, 200.0, 3000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g2-drag-motion-flags", flags == (PN_TOOK | PN_WHOLE));
	(void)scene_frame(&scene, 4000ULL);
	check("g2-drag-live-width", pn_width(&scene.panes, 0U) == 270);
	ev = make_axis(KL_WINDOW_AXIS, 0.0, 12.0, 4500ULL);
	check("g2-drag-swallows-axis", feed_window_event(&scene, &ev, KL_SCALE_BASE) == PN_TOOK);
	ev = make_button(KL_BUTTON_RIGHT, 1, 275.0, 200.0, 4600ULL);
	check("g2-drag-swallows-other-btn", feed_window_event(&scene, &ev, KL_SCALE_BASE) == PN_TOOK);
	ev = make_button(KL_BUTTON_LEFT, 0, 275.0, 200.0, 5000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g2-release-flags", (flags & PN_TOOK) != 0U);
	check("g2-release-chosen", scene.panes.panes[0].chosen == 270 && scene.panes.panes[0].save_pending == 1);
	check("g2-release-report", pn_take_report(&scene.panes, &report) == 1 && report.index == 0U && report.from == 220 && report.to == 270 && strcmp(report.way, "live") == 0);
	(void)scene_frame(&scene, 6000ULL);

	/* 2) Motion < 4 units changes nothing and does not alter chosen. */
	ev = make_button(KL_BUTTON_LEFT, 1, 275.0, 200.0, 1000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_motion(278.5, 200.0, 1001000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g2-sub4-motion-took-only", flags == PN_TOOK);
	(void)scene_frame(&scene, 1002000ULL);
	check("g2-sub4-width-unchanged", pn_width(&scene.panes, 0U) == 270);
	ev = make_button(KL_BUTTON_LEFT, 0, 278.5, 200.0, 1003000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g2-sub4-no-report", pn_take_report(&scene.panes, &report) == 0);
	(void)scene_frame(&scene, 1004000ULL);

	/* 3) Drag past maximum clamps to 360 and extra motions past limit return PN_TOOK only. */
	ev = make_button(KL_BUTTON_LEFT, 1, 275.0, 200.0, 2000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_motion(600.0, 200.0, 2001000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 2002000ULL);
	check("g2-clamp-max", pn_width(&scene.panes, 0U) == 360);
	ev = make_motion(650.0, 200.0, 2003000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g2-clamp-extra-took-only", flags == PN_TOOK);
	ev = make_button(KL_BUTTON_LEFT, 0, 650.0, 200.0, 2004000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)pn_take_report(&scene.panes, &report);
	(void)scene_frame(&scene, 2005000ULL);

	/* 4) Escape during live drag restores BOTH chosen (360) and now (360) without saving. */
	scene.panes.panes[0].save_pending = 0;
	scene.panes.panes[0].save_ready = 0;
	ev = make_button(KL_BUTTON_LEFT, 1, 365.0, 200.0, 3000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_motion(250.0, 200.0, 3001000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 3002000ULL);
	check("g2-esc-moved", pn_width(&scene.panes, 0U) == 245);
	ev = make_key(KL_KEY_ESC, 1, 0U, 3003000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g2-esc-flags", flags == (PN_TOOK | PN_WHOLE));
	check("g2-esc-restores-chosen-and-now", scene.panes.panes[0].chosen == 360 && pn_width(&scene.panes, 0U) == 360);
	check("g2-esc-no-save", scene.panes.panes[0].save_pending == 0);
	(void)scene_frame(&scene, 3004000ULL);

	/* 5) Focus lost ends drag at current width without PN_TOOK. */
	ev = make_button(KL_BUTTON_LEFT, 1, 365.0, 200.0, 4000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_motion(305.0, 200.0, 4001000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 4002000ULL);
	ev = make_focus(0, 4003000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g2-focus-lost-no-took", (flags & PN_TOOK) == 0U && (flags & (PN_PART | PN_WHOLE)) != 0U);
	check("g2-focus-lost-commits", scene.panes.panes[0].chosen == 300 && !scene.panes.dragging);
	(void)pn_take_report(&scene.panes, &report);
	(void)scene_frame(&scene, 4004000ULL);

	/* 6) Missed release followed by new press: commits current width, then treats press normally. */
	ev = make_button(KL_BUTTON_LEFT, 1, 305.0, 200.0, 5000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_motion(265.0, 200.0, 5001000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 5002000ULL);
	ev = make_button(KL_BUTTON_LEFT, 1, 50.0, 100.0, 5003000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g2-missed-rel-outside-passes", (flags & PN_TOOK) == 0U && !scene.panes.dragging && scene.panes.panes[0].chosen == 260);
	ev = make_button(KL_BUTTON_LEFT, 0, 50.0, 100.0, 5004000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)pn_take_report(&scene.panes, &report);
	(void)scene_frame(&scene, 5005000ULL);

	/* 7) Double click within 400 ms resets to default 220. */
	ev = make_button(KL_BUTTON_LEFT, 1, 265.0, 200.0, 6000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_button(KL_BUTTON_LEFT, 0, 265.0, 200.0, 6050000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_button(KL_BUTTON_LEFT, 1, 265.0, 200.0, 6200000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_button(KL_BUTTON_LEFT, 0, 265.0, 200.0, 6250000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g2-dblclick-flags", flags == (PN_TOOK | PN_WHOLE));
	check("g2-dblclick-chosen-0", scene.panes.panes[0].chosen == 0 && scene.panes.panes[0].save_pending == 1);
	(void)scene_frame(&scene, 6260000ULL);
	check("g2-dblclick-default-width", pn_width(&scene.panes, 0U) == 220);

	/* 8) No lit row while dragging AND after releasing outside the window (LEAVE then release). */
	ev = make_motion(100.0, 80.0, 7000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 7001000ULL);
	check("g2-row-lit-before-grab", (scene.row_states[0] & KL_HIT_HOT) != 0U);

	/* Grabs the gap directly while row 0 was still lit (without moving off row 0 first). */
	ev = make_button(KL_BUTTON_LEFT, 1, 225.0, 80.0, 7002000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_motion(265.0, 80.0, 7003000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 7004000ULL);
	any_hot = 0;
	for (row = 0U; row < 8U; row++) {
		if ((scene.row_states[row] & KL_HIT_HOT) != 0U)
			any_hot = 1;
	}
	check("g2-no-hot-row-during-drag", any_hot == 0);

	/* Leaves the window and releases (with stale row coordinates as Wayland sends). */
	ev = make_leave(7005000ULL);
	check("g2-leave-swallowed-during-drag", feed_window_event(&scene, &ev, KL_SCALE_BASE) == PN_TOOK);
	ev = make_button(KL_BUTTON_LEFT, 0, 100.0, 80.0, 7006000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 7007000ULL);
	any_hot = 0;
	for (row = 0U; row < 8U; row++) {
		if ((scene.row_states[row] & KL_HIT_HOT) != 0U)
			any_hot = 1;
	}
	check("g2-no-hot-row-after-outside-release", any_hot == 0);

	/* 9) pn_let_go mid-drag stops drag so later motion does not change width. */
	ev = make_motion(265.0, 200.0, 8000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_button(KL_BUTTON_LEFT, 1, 265.0, 200.0, 8001000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_motion(295.0, 200.0, 8002000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 8003000ULL);
	check("g2-letgo-before", pn_width(&scene.panes, 0U) == 290);
	flags = pn_let_go(&scene.panes, scene.ui);
	check("g2-letgo-no-took", (flags & PN_TOOK) == 0U && !scene.panes.dragging);
	ev = make_motion(340.0, 200.0, 8004000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 8005000ULL);
	check("g2-letgo-after-motion-unchanged", pn_width(&scene.panes, 0U) == 290);

	/* 10) Holding mouse button outside band and crossing the band does not show hover bar. */
	ev = make_motion(50.0, 200.0, 9000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_button(KL_BUTTON_LEFT, 1, 50.0, 200.0, 9001000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_motion(295.0, 200.0, 9002000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g2-held-button-no-bar", flags == 0U && scene.panes.hover_pane == -1);
	ev = make_button(KL_BUTTON_LEFT, 0, 50.0, 200.0, 9003000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);

	/* 11) Non-finite coordinates are ignored. */
	ev = make_motion(NAN, 200.0, 9500000ULL);
	check("g2-nan-ignored", pn_input(&scene.panes, scene.ui, &ev, KL_SCALE_BASE) == 0U);
	ev = make_motion(INFINITY, 200.0, 9501000ULL);
	check("g2-inf-ignored", pn_input(&scene.panes, scene.ui, &ev, KL_SCALE_BASE) == 0U);
	scene_release(&scene);

	/* 12) Right-hand pane direction (Calendar panel): moving left widens, moving right narrows. */
	normal[0] = 300;
	normal[1] = 212;
	check("g2-cal-scene", scene_init(&scene, cal_specs, 2U, 544, 1280, 400, 8, normal, 3U, 1) == 0);
	(void)scene_frame(&scene, 1000ULL);
	ev = make_button(KL_BUTTON_LEFT, 1, 976.0, 200.0, 2000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_motion(916.0, 200.0, 3000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 4000ULL);
	check("g2-right-pane-left-widens", pn_width(&scene.panes, 0U) == 360);
	ev = make_motion(996.0, 200.0, 5000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 6000ULL);
	check("g2-right-pane-right-narrows", pn_width(&scene.panes, 0U) == 280);
	scene_release(&scene);

	/* 13) Scales 96, 144, and 192 produce identical logical widths for the same logical drag. */
	scales[0] = 96U;
	scales[1] = 144U;
	scales[2] = 192U;
	normal[0] = 220;
	normal[1] = 340;
	for (si = 0U; si < 3U; si++) {
		factor = (double)scales[si] / (double)KL_SCALE_BASE;
		(void)scene_init(&scene, mail_specs, 2U, 440, 1180, 400, 10, normal, 3U, 1);
		(void)scene_frame(&scene, 1000ULL);
		ev = make_button(KL_BUTTON_LEFT, 1, 225.0 * factor, 200.0 * factor, 2000ULL);
		(void)feed_window_event(&scene, &ev, scales[si]);
		ev = make_motion(285.0 * factor, 200.0 * factor, 3000ULL);
		(void)feed_window_event(&scene, &ev, scales[si]);
		(void)scene_frame(&scene, 4000ULL);
		ev = make_button(KL_BUTTON_LEFT, 0, 285.0 * factor, 200.0 * factor, 5000ULL);
		(void)feed_window_event(&scene, &ev, scales[si]);
		scale_widths[si] = pn_width(&scene.panes, 0U);
		scene_release(&scene);
	}
	check("g2-scales-96-144-192-match", scale_widths[0] == 280 && scale_widths[1] == 280 && scale_widths[2] == 280);
}

/*
 * Group 3: Touch scrolling parity, (7,3) horizontal steal + kl_ui_end == 0,
 * gap touch + double tap, tap reaching row, 2nd finger, 500 ms long press,
 * TOUCH_CANCEL with 2nd finger on kl_ui, and pn_let_go recovery.
 */
static void
test_group3_touch(void)
{
	static const struct pn_spec left_specs[1] = {
		{ "music.pane.albums", PN_LEFT, 180, 420 }
	};
	struct test_scene with_panes;
	struct test_scene no_panes;
	struct test_scene scene;
	struct kl_window_event ev;
	struct kl_event uev;
	int normal[1];
	int step;
	int moving;
	int got_long_press;
	int taken;
	unsigned flags;
	uint64_t t;

	/* 1) Vertical swipe in outer finger band (x=214, 6px inside left pane) scrolls identically with vs without panes. */
	normal[0] = 220;
	check("g3-vert-init-a", scene_init(&with_panes, left_specs, 1U, 420, 1040, 400, 8, normal, 1U, 1) == 0);
	check("g3-vert-init-b", scene_init(&no_panes, left_specs, 1U, 420, 1040, 400, 8, normal, 1U, 1) == 0);
	with_panes.has_scroll = 1;
	no_panes.has_scroll = 1;
	(void)scene_frame(&with_panes, 100000ULL);
	(void)scene_frame(&no_panes, 100000ULL);

	t = 200000ULL;
	ev = make_touch_down(1, 214.0, 260.0, t);
	flags = feed_window_event(&with_panes, &ev, KL_SCALE_BASE);
	check("g3-vert-down-not-took", flags == 0U);
	(void)kl_ui_touch_down(no_panes.ui, 1, t, t, 214.0, 260.0);
	for (step = 1; step <= 10; step++) {
		t += 16000ULL;
		ev = make_touch_motion(1, 214.0, 260.0 - (double)step * 12.0, t);
		flags = feed_window_event(&with_panes, &ev, KL_SCALE_BASE);
		check("g3-vert-motion-not-took", flags == 0U);
		(void)kl_ui_touch_motion(no_panes.ui, 1, t, t, 214.0, 260.0 - (double)step * 12.0);
		(void)scene_frame(&with_panes, t);
		(void)scene_frame(&no_panes, t);
	}
	t += 16000ULL;
	ev = make_touch_up(1, t);
	(void)feed_window_event(&with_panes, &ev, KL_SCALE_BASE);
	(void)kl_ui_touch_up(no_panes.ui, 1, t, t);
	(void)scene_frame(&with_panes, t);
	(void)scene_frame(&no_panes, t);
	check("g3-vert-scroll-moved", with_panes.scroll.y > 50.0);
	check("g3-vert-scroll-identical", fabs(with_panes.scroll.y - no_panes.scroll.y) < 0.001);
	check("g3-vert-width-unchanged", pn_width(&with_panes.panes, 0U) == 220);
	scene_release(&with_panes);
	scene_release(&no_panes);

	/* 2) Single (7, 3) motion steals watched finger, cancels kl_ui scroll, and kl_ui_end returns 0 before lift. */
	check("g3-steal-init", scene_init(&scene, left_specs, 1U, 420, 1040, 400, 8, normal, 1U, 1) == 0);
	scene.has_scroll = 1;
	(void)scene_frame(&scene, 100000ULL);
	t = 200000ULL;
	ev = make_touch_down(10, 214.0, 150.0, t);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g3-steal-down-pass", flags == 0U);
	t += 16000ULL;
	ev = make_touch_motion(10, 221.0, 153.0, t);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g3-steal-7-3-took", (flags & PN_TOOK) != 0U && (flags & PN_STOLE) == 0U);
	check("g3-steal-7-3-whole", (flags & PN_WHOLE) != 0U);
	(void)scene_frame(&scene, t);
	check("g3-steal-width-227", pn_width(&scene.panes, 0U) == 227);
	check("g3-steal-scroll-zero", fabs(scene.scroll.y) < 0.001);

	/* Advances past scroll bar fade while finger 10 is STILL down: kl_ui_end must return 0. */
	t += KL_SCROLL_FADE_US + 50000ULL;
	moving = scene_frame(&scene, t);
	check("g3-steal-ui-end-zero-before-up", moving == 0);
	ev = make_touch_up(10, t + 10000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g3-steal-up-took", (flags & PN_TOOK) != 0U);
	scene_release(&scene);

	/* 3) Touch directly inside gap takes from down and double-taps back to default. */
	check("g3-gap-init", scene_init(&scene, left_specs, 1U, 420, 1040, 400, 8, normal, 1U, 1) == 0);
	(void)scene_frame(&scene, 100000ULL);
	ev = make_touch_down(20, 224.0, 150.0, 200000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g3-gap-down-took", flags == (PN_TOOK | PN_PART));
	ev = make_touch_motion(20, 284.0, 150.0, 216000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 216000ULL);
	ev = make_touch_up(20, 232000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 232000ULL);
	check("g3-gap-drag-280", pn_width(&scene.panes, 0U) == 280);

	/* Double tap inside gap at 284 within 400 ms resets to 220. */
	ev = make_touch_down(21, 284.0, 150.0, 1000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_touch_up(21, 1040000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_touch_down(22, 284.0, 150.0, 1200000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_touch_up(22, 1240000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g3-gap-dbltap-whole", flags == (PN_TOOK | PN_WHOLE));
	(void)scene_frame(&scene, 1250000ULL);
	check("g3-gap-dbltap-default", pn_width(&scene.panes, 0U) == 220);

	/* 4) Tap in outer finger band reaches the row below. */
	ev = make_touch_down(30, 214.0, 75.0, 2000000ULL);
	check("g3-tap-down-pass", feed_window_event(&scene, &ev, KL_SCALE_BASE) == 0U);
	ev = make_touch_up(30, 2040000ULL);
	check("g3-tap-up-pass", feed_window_event(&scene, &ev, KL_SCALE_BASE) == 0U);
	(void)scene_frame(&scene, 2050000ULL);
	check("g3-tap-clicked-row", (scene.row_states[0] & (KL_HIT_CLICKED | KL_HIT_TOUCHED)) == (KL_HIT_CLICKED | KL_HIT_TOUCHED));

	/* 5) Second finger drops watch so horizontal motion is not stolen. */
	ev = make_touch_down(40, 214.0, 150.0, 3000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_touch_down(41, 100.0, 150.0, 3010000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_touch_motion(40, 240.0, 150.0, 3020000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g3-second-finger-drops-watch", flags == 0U && !scene.panes.dragging);
	ev = make_touch_up(40, 3030000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_touch_up(41, 3040000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 3050000ULL);

	/* 6) 500 ms hold at outer edge triggers kl_ui long press and subsequent horizontal move does not steal. */
	while (kl_ui_take(scene.ui, &uev))
		;
	ev = make_touch_down(50, 214.0, 75.0, 4000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 4510000ULL);
	got_long_press = 0;
	for (;;) {
		taken = kl_ui_take(scene.ui, &uev);
		if (!taken)
			break;
		if (uev.kind == KL_EVENT_LONG_PRESS)
			got_long_press = 1;
	}
	check("g3-long-press-arrived", got_long_press == 1);
	ev = make_touch_motion(50, 260.0, 75.0, 4520000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g3-long-press-not-stolen", flags == 0U && !scene.panes.dragging);
	ev = make_touch_up(50, 4530000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 4540000ULL);

	/* 7) Finger 1 drags gap, finger 2 touches kl_ui, TOUCH_CANCEL comes -> NOT PN_TOOK, then next tap works. */
	ev = make_touch_down(60, 224.0, 150.0, 5000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_touch_motion(60, 274.0, 150.0, 5016000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 5016000ULL);
	check("g3-cancel-dragged-to-270", pn_width(&scene.panes, 0U) == 270);
	ev = make_touch_down(61, 80.0, 75.0, 5020000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g3-cancel-finger2-reaches-ui", flags == 0U);
	ev = make_touch_cancel(5030000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g3-cancel-no-took", (flags & PN_TOOK) == 0U && (flags & PN_WHOLE) != 0U);
	(void)scene_frame(&scene, 5040000ULL);
	check("g3-cancel-restored-220", pn_width(&scene.panes, 0U) == 220);

	/* Next tap on row 0 works cleanly because kl_ui also received TOUCH_CANCEL. */
	ev = make_touch_down(62, 80.0, 75.0, 6000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_touch_up(62, 6030000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 6040000ULL);
	check("g3-cancel-next-tap-works", (scene.row_states[0] & (KL_HIT_CLICKED | KL_HIT_TOUCHED)) == (KL_HIT_CLICKED | KL_HIT_TOUCHED));

	/* 8) After pn_let_go (simulating an app card drag eating TOUCH_UP), next finger band works. */
	ev = make_touch_down(70, 80.0, 200.0, 7000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)pn_let_go(&scene.panes, scene.ui);
	(void)kl_ui_touch_cancel(scene.ui, 7010000ULL);
	ev = make_touch_down(71, 214.0, 150.0, 7100000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_touch_motion(71, 224.0, 150.0, 7116000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g3-letgo-next-finger-works", (flags & PN_TOOK) != 0U && scene.panes.dragging);
	ev = make_touch_up(71, 7130000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 7140000ULL);

	/* 9) Unknown finger id motion/up is ignored. */
	ev = make_touch_motion(999, 250.0, 150.0, 8000000ULL);
	check("g3-unknown-finger-motion", pn_input(&scene.panes, scene.ui, &ev, KL_SCALE_BASE) == 0U);
	ev = make_touch_up(999, 8001000ULL);
	check("g3-unknown-finger-up", pn_input(&scene.panes, scene.ui, &ev, KL_SCALE_BASE) == 0U);
	scene_release(&scene);
}

/*
 * Group 4: Keyboard Tab order, arrows, Shift, Home, End, Enter/Space redraw
 * via pn_tick, Escape focus clear, right-pane direction, unclaimed keys,
 * hidden focus clearing, and 500 ms save timer.
 */
static void
test_group4_keyboard(void)
{
	static const struct pn_spec left_specs[1] = {
		{ "music.pane.albums", PN_LEFT, 180, 420 }
	};
	static const struct pn_spec right_specs[1] = {
		{ "calendar.pane.panel", PN_RIGHT, 280, 460 }
	};
	struct test_scene scene;
	struct kl_event uev;
	int normal[1];
	int taken;
	int saw_app_key;
	unsigned flags;

	/* Sets up left pane with left button -> gap 0 -> right button. */
	normal[0] = 220;
	check("g4-left-init", scene_init(&scene, left_specs, 1U, 420, 1040, 400, 8, normal, 1U, 1) == 0);
	scene.has_buttons = 1;
	(void)scene_frame(&scene, 100000ULL);

	/* Tab order: left button -> gap -> right button, Shift+Tab back to gap. */
	(void)kl_ui_key(scene.ui, KL_KEY_TAB, 1, 0U);
	(void)scene_frame(&scene, 110000ULL);
	check("g4-tab-1-left-btn", kl_ui_has_focus(scene.ui, TEST_ID_LEFT_BTN, 0U) == 1);
	(void)kl_ui_key(scene.ui, KL_KEY_TAB, 1, 0U);
	(void)scene_frame(&scene, 120000ULL);
	check("g4-tab-2-gap", kl_ui_has_focus(scene.ui, TEST_ID_PANES, 0U) == 1);
	(void)kl_ui_key(scene.ui, KL_KEY_TAB, 1, 0U);
	(void)scene_frame(&scene, 130000ULL);
	check("g4-tab-3-right-btn", kl_ui_has_focus(scene.ui, TEST_ID_RIGHT_BTN, 0U) == 1);
	(void)kl_ui_key(scene.ui, KL_KEY_TAB, 1, KL_MOD_SHIFT);
	(void)scene_frame(&scene, 140000ULL);
	check("g4-shift-tab-back-gap", kl_ui_has_focus(scene.ui, TEST_ID_PANES, 0U) == 1);

	/* Right (+8), Shift+Right (+40), Left (-8), Home (180), End (420). */
	(void)kl_ui_key(scene.ui, KL_KEY_RIGHT, 1, 0U);
	(void)scene_frame(&scene, 1000000ULL);
	taken = kl_ui_take(scene.ui, &uev);
	check("g4-right-event", taken == 1 && uev.kind == KL_EVENT_KEY);
	flags = pn_key(&scene.panes, scene.ui, &uev, 1000000ULL);
	check("g4-right-plus8", flags == (PN_TOOK | PN_WHOLE) && pn_width(&scene.panes, 0U) == 228);
	check("g4-wait-500ms", pn_wait(&scene.panes, 1000000ULL) == 500);
	check("g4-wait-250ms", pn_wait(&scene.panes, 1250000ULL) == 250);
	check("g4-not-ready-before-500ms", scene.panes.panes[0].save_ready == 0);
	(void)pn_tick(&scene.panes, scene.ui, 1500000ULL);
	check("g4-ready-at-500ms", scene.panes.panes[0].save_ready == 1 && pn_wait(&scene.panes, 1500000ULL) == -1);

	uev.code = KL_KEY_RIGHT;
	uev.modifiers = KL_MOD_SHIFT;
	flags = pn_key(&scene.panes, scene.ui, &uev, 2000000ULL);
	check("g4-shift-right-plus40", flags == (PN_TOOK | PN_WHOLE) && pn_width(&scene.panes, 0U) == 268);

	uev.code = KL_KEY_LEFT;
	uev.modifiers = 0U;
	flags = pn_key(&scene.panes, scene.ui, &uev, 2010000ULL);
	check("g4-left-minus8", flags == (PN_TOOK | PN_WHOLE) && pn_width(&scene.panes, 0U) == 260);

	uev.code = KL_KEY_HOME;
	uev.modifiers = 0U;
	flags = pn_key(&scene.panes, scene.ui, &uev, 2020000ULL);
	check("g4-home-min", flags == (PN_TOOK | PN_WHOLE) && pn_width(&scene.panes, 0U) == 180);

	uev.code = KL_KEY_END;
	uev.modifiers = 0U;
	flags = pn_key(&scene.panes, scene.ui, &uev, 2030000ULL);
	check("g4-end-max", flags == (PN_TOOK | PN_WHOLE) && pn_width(&scene.panes, 0U) == 420);

	/* Unclaimed keys (Ctrl+Right, Alt+Left, Super+Right, Up) remain for the application. */
	uev.code = KL_KEY_RIGHT;
	uev.modifiers = KL_MOD_CTRL;
	check("g4-ctrl-right-unclaimed", pn_key(&scene.panes, scene.ui, &uev, 2040000ULL) == 0U);
	uev.code = KL_KEY_LEFT;
	uev.modifiers = KL_MOD_ALT;
	check("g4-alt-left-unclaimed", pn_key(&scene.panes, scene.ui, &uev, 2041000ULL) == 0U);
	uev.code = KL_KEY_RIGHT;
	uev.modifiers = KL_MOD_SUPER;
	check("g4-super-right-unclaimed", pn_key(&scene.panes, scene.ui, &uev, 2042000ULL) == 0U);
	(void)kl_ui_key(scene.ui, KL_KEY_UP, 1, 0U);
	(void)scene_frame(&scene, 2043000ULL);
	saw_app_key = 0;
	for (;;) {
		taken = kl_ui_take(scene.ui, &uev);
		if (!taken)
			break;
		if (pn_key(&scene.panes, scene.ui, &uev, 2043000ULL) == 0U && uev.kind == KL_EVENT_KEY && uev.code == KL_KEY_UP)
			saw_app_key = 1;
	}
	check("g4-other-key-remains-for-app", saw_app_key == 1);

	/* Enter via kl_ui_key -> kl_icon_button in pn_handle resets to default and triggers pn_tick -> PN_WHOLE. */
	(void)kl_ui_key(scene.ui, KL_KEY_ENTER, 1, 0U);
	(void)scene_frame(&scene, 2100000ULL);
	check("g4-enter-wait-zero", pn_wait(&scene.panes, 2100000ULL) == 0);
	flags = pn_tick(&scene.panes, scene.ui, 2100000ULL);
	check("g4-enter-tick-whole", flags == PN_WHOLE);
	check("g4-enter-tick-once", pn_tick(&scene.panes, scene.ui, 2100000ULL) == 0U);
	(void)scene_frame(&scene, 2110000ULL);
	check("g4-enter-next-draw-default", pn_width(&scene.panes, 0U) == 220);

	/* Esc clears focus. */
	uev.kind = KL_EVENT_KEY;
	uev.code = KL_KEY_ESC;
	uev.modifiers = 0U;
	flags = pn_key(&scene.panes, scene.ui, &uev, 2200000ULL);
	check("g4-esc-clears-focus", flags == (PN_TOOK | PN_PART) && kl_ui_has_focus(scene.ui, TEST_ID_PANES, 0U) == 0);

	/* Hidden gap with focus clears focus when pn_key runs. */
	kl_ui_set_focus(scene.ui, TEST_ID_PANES, 0U);
	scene.shown = 0U;
	(void)scene_frame(&scene, 2300000ULL);
	uev.code = KL_KEY_RIGHT;
	uev.modifiers = 0U;
	flags = pn_key(&scene.panes, scene.ui, &uev, 2310000ULL);
	check("g4-hidden-clears-focus", flags == 0U && kl_ui_has_focus(scene.ui, TEST_ID_PANES, 0U) == 0);
	scene_release(&scene);

	/* Right-hand pane keyboard direction: Left widens, Right narrows. */
	normal[0] = 300;
	check("g4-right-init", scene_init(&scene, right_specs, 1U, 544, 1280, 400, 8, normal, 1U, 1) == 0);
	(void)scene_frame(&scene, 100000ULL);
	kl_ui_set_focus(scene.ui, TEST_ID_PANES, 0U);
	uev.kind = KL_EVENT_KEY;
	uev.code = KL_KEY_LEFT;
	uev.modifiers = 0U;
	flags = pn_key(&scene.panes, scene.ui, &uev, 200000ULL);
	check("g4-right-pane-key-left-widens", flags == (PN_TOOK | PN_WHOLE) && pn_width(&scene.panes, 0U) == 308);
	uev.code = KL_KEY_RIGHT;
	uev.modifiers = KL_MOD_SHIFT;
	flags = pn_key(&scene.panes, scene.ui, &uev, 210000ULL);
	check("g4-right-pane-key-shift-right-narrows", flags == (PN_TOOK | PN_WHOLE) && pn_width(&scene.panes, 0U) == 280);
	scene_release(&scene);
}

/*
 * Group 5: Motion coalescing (1000 motions / 100 draws -> <= 100 changes),
 * guide mode after 200 ms frame (0 whole before release, 1 on release),
 * damage area bounds for 1-per-draw and 10-per-draw, and mid-drag live->guide.
 */
static void
test_group5_perf_and_guide(void)
{
	static const struct pn_spec left_specs[1] = {
		{ "music.pane.albums", PN_LEFT, 180, 420 }
	};
	struct test_scene scene;
	struct kl_window_event ev;
	struct kl_rect parts[KL_FRAME_PARTS_MAX];
	struct pn_report report;
	int normal[1];
	int draw_idx;
	int sub;
	int prev_w;
	int cur_w;
	int changes;
	int whole_before;
	int whole_after;
	int need;
	int step;
	int old_x;
	int new_x;
	int min_x;
	int max_x;
	int pos_x;
	unsigned part_count;
	unsigned flags;
	long area;
	long limit_area;
	double x;
	uint64_t t;

	/* 1) Live mode: 1000 motions and 100 draws -> width changes <= 100 times. */
	normal[0] = 220;
	check("g5-live-init", scene_init(&scene, left_specs, 1U, 420, 1040, 400, 8, normal, 1U, 1) == 0);
	(void)scene_frame(&scene, 100000ULL);
	pn_drawn(&scene.panes, 100000ULL, 105000ULL, 1);

	ev = make_button(KL_BUTTON_LEFT, 1, 224.0, 200.0, 200000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	prev_w = pn_width(&scene.panes, 0U);
	changes = 0;
	t = 200000ULL;
	for (draw_idx = 0; draw_idx < 100; draw_idx++) {
		for (sub = 0; sub < 10; sub++) {
			t += 1000ULL;
			x = 224.0 + (double)((draw_idx * 10 + sub) % 180) + 5.0;
			ev = make_motion(x, 200.0, t);
			(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
			cur_w = pn_width(&scene.panes, 0U);
			if (cur_w != prev_w) {
				changes++;
				prev_w = cur_w;
			}
		}
		(void)scene_frame(&scene, t);
		pn_drawn(&scene.panes, t, t + 5000ULL, 1);
		cur_w = pn_width(&scene.panes, 0U);
		if (cur_w != prev_w) {
			changes++;
			prev_w = cur_w;
		}
	}
	check("g5-live-1000m-100d-le-100", changes > 0 && changes <= 100);
	ev = make_button(KL_BUTTON_LEFT, 0, 300.0, 200.0, t + 1000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, t + 2000ULL);

	/* 2) After 200 ms whole frame: guide drag does 0 whole frames until release, then 1 whole frame. */
	pn_drawn(&scene.panes, 0ULL, 200000ULL, 1);
	whole_before = 0;
	whole_after = 0;
	pos_x = pn_width(&scene.panes, 0U) + 4;
	ev = make_button(KL_BUTTON_LEFT, 1, (double)pos_x, 200.0, 1000000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	if ((flags & PN_WHOLE) != 0U)
		whole_before++;
	need = kl_ui_take_frame(scene.ui, parts, KL_FRAME_PARTS_MAX, &part_count);
	check("g5-guide-grab-parts", need == KL_FRAME_PARTS);
	(void)scene_frame(&scene, 1001000ULL);
	pn_drawn(&scene.panes, 1001000ULL, 1004000ULL, 0);

	/* 1 motion + 1 draw repeated: damaged area <= 36 * height and covers both old and new line bands. */
	old_x = scene.panes.drawn_line_x;
	for (step = 1; step <= 8; step++) {
		new_x = pos_x + step * 10;
		ev = make_motion((double)new_x, 200.0, 1010000ULL + (uint64_t)step * 10000ULL);
		flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
		if ((flags & PN_WHOLE) != 0U)
			whole_before++;
		need = kl_ui_take_frame(scene.ui, parts, KL_FRAME_PARTS_MAX, &part_count);
		check("g5-guide-1m1d-parts", need == KL_FRAME_PARTS);
		check("g5-guide-1m1d-covers-old", parts_cover_band(parts, part_count, old_x, 0, scene.height));
		check("g5-guide-1m1d-covers-new", parts_cover_band(parts, part_count, new_x, 0, scene.height));
		area = parts_total_area(parts, part_count);
		check("g5-guide-1m1d-area-le-36h", area <= 36L * (long)scene.height);
		(void)scene_frame(&scene, 1015000ULL + (uint64_t)step * 10000ULL);
		pn_drawn(&scene.panes, 1015000ULL, 1018000ULL, 0);
		old_x = scene.panes.drawn_line_x;
	}

	/* 10 motions + 1 draw: damaged area <= (span + 12) * height, 0 whole frames. */
	min_x = old_x;
	max_x = old_x;
	for (step = 1; step <= 10; step++) {
		new_x = old_x - step * 6;
		if (new_x < min_x)
			min_x = new_x;
		if (new_x > max_x)
			max_x = new_x;
		ev = make_motion((double)new_x, 200.0, 2000000ULL + (uint64_t)step * 1000ULL);
		flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
		if ((flags & PN_WHOLE) != 0U)
			whole_before++;
	}
	need = kl_ui_take_frame(scene.ui, parts, KL_FRAME_PARTS_MAX, &part_count);
	check("g5-guide-10m1d-parts", need == KL_FRAME_PARTS);
	check("g5-guide-10m1d-covers-old", parts_cover_band(parts, part_count, old_x, 0, scene.height));
	check("g5-guide-10m1d-covers-end", parts_cover_band(parts, part_count, new_x, 0, scene.height));
	area = parts_total_area(parts, part_count);
	limit_area = (long)(max_x - min_x + 12) * (long)scene.height;
	check("g5-guide-10m1d-area-le-span12", area <= limit_area);
	(void)scene_frame(&scene, 2020000ULL);
	pn_drawn(&scene.panes, 2020000ULL, 2023000ULL, 0);

	/* Release applies width in 1 whole draw and emits guide report with whole_us == 200000. */
	ev = make_button(KL_BUTTON_LEFT, 0, (double)new_x, 200.0, 2030000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	if ((flags & PN_WHOLE) != 0U)
		whole_after++;
	check("g5-guide-whole-0-before-1-after", whole_before == 0 && whole_after == 1);
	check("g5-guide-report", pn_take_report(&scene.panes, &report) == 1 && strcmp(report.way, "guide") == 0 && report.whole_us == 200000ULL);
	(void)scene_frame(&scene, 2040000ULL);

	/* 3) Live drag switches to guide after two consecutive 41 ms whole frames and stays guide. */
	pn_drawn(&scene.panes, 0ULL, 10000ULL, 1);
	pos_x = pn_width(&scene.panes, 0U) + 4;
	ev = make_button(KL_BUTTON_LEFT, 1, (double)pos_x, 200.0, 3000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g5-switch-starts-live", scene.panes.drag_guide == 0);

	/* Partial slow frames (whole=0) do not trigger guide switch. */
	pn_drawn(&scene.panes, 0ULL, 50000ULL, 0);
	pn_drawn(&scene.panes, 0ULL, 50000ULL, 0);
	check("g5-switch-ignores-partial", scene.panes.drag_guide == 0);

	/* First 41 ms whole frame keeps live; second consecutive 41 ms whole frame switches to guide. */
	ev = make_motion((double)(pos_x + 20), 200.0, 3010000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g5-switch-frame1-live", (flags & PN_WHOLE) != 0U);
	(void)scene_frame(&scene, 3015000ULL);
	pn_drawn(&scene.panes, 0ULL, 41000ULL, 1);
	check("g5-switch-after-1-slow-still-live", scene.panes.drag_guide == 0);

	ev = make_motion((double)(pos_x + 40), 200.0, 3020000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g5-switch-frame2-live", (flags & PN_WHOLE) != 0U);
	(void)scene_frame(&scene, 3025000ULL);
	pn_drawn(&scene.panes, 0ULL, 41000ULL, 1);
	check("g5-switch-after-2-slow-is-guide", scene.panes.drag_guide == 1);

	/* Motion now returns PN_PART (not PN_WHOLE), and a fast frame does not revert to live. */
	ev = make_motion((double)(pos_x + 70), 200.0, 3030000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g5-switch-now-guide-part", flags == (PN_TOOK | PN_PART));
	pn_drawn(&scene.panes, 0ULL, 5000ULL, 1);
	check("g5-switch-never-reverts-live", scene.panes.drag_guide == 1);
	ev = make_button(KL_BUTTON_LEFT, 0, (double)(pos_x + 70), 200.0, 3040000ULL);
	flags = feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g5-switch-release-whole", flags == (PN_TOOK | PN_WHOLE));
	scene_release(&scene);
}

/*
 * Group 6: Pixel identity of partial clipped redraws vs whole redraws for
 * hover bar, drag line (including moving guide line), and focus ring, across
 * opaque & glass and light & dark appearances.
 */
static void
test_group6_pixels(void)
{
	static const struct pn_spec left_specs[1] = {
		{ "music.pane.albums", PN_LEFT, 180, 420 }
	};
	struct test_scene scene;
	struct kl_canvas whole_canvas;
	struct kl_window_event ev;
	struct kl_rect parts[KL_FRAME_PARTS_MAX];
	uint32_t *whole_pixels;
	uint32_t *idle_pixels;
	size_t byte_size;
	int normal[1];
	int appearance_idx;
	int glass;
	int need;
	unsigned part_count;
	unsigned pi;

	normal[0] = 220;
	byte_size = (size_t)TEST_CANVAS_W * (size_t)TEST_CANVAS_H * sizeof(uint32_t);
	whole_pixels = calloc((size_t)TEST_CANVAS_W * (size_t)TEST_CANVAS_H, sizeof(uint32_t));
	idle_pixels = calloc((size_t)TEST_CANVAS_W * (size_t)TEST_CANVAS_H, sizeof(uint32_t));
	if (whole_pixels == NULL || idle_pixels == NULL) {
		free(whole_pixels);
		free(idle_pixels);
		check("g6-alloc", 0);
		return;
	}
	check("g6-whole-canvas", kl_canvas_init(&whole_canvas, whole_pixels, (size_t)TEST_CANVAS_W, TEST_CANVAS_W, TEST_CANVAS_H) == 0);

	/* Tests all four combinations: light/dark x opaque/glass. */
	for (appearance_idx = 0; appearance_idx < 2; appearance_idx++) {
		test_appearance = appearance_idx == 0 ? KL_APPEARANCE_LIGHT : KL_APPEARANCE_DARK;
		for (glass = 0; glass < 2; glass++) {
			check("g6-scene-init", scene_init(&scene, left_specs, 1U, 420, TEST_CANVAS_W, TEST_CANVAS_H, glass ? 8 : 0, normal, 1U, 1) == 0);
			scene.glass = glass;
			(void)scene_frame(&scene, 100000ULL);
			memcpy(idle_pixels, scene.pixels, byte_size);

			/* 1) Idle -> hover bar via partial redraw matches whole redraw and differs from idle. */
			ev = make_motion(222.0, 200.0, 200000ULL);
			(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
			need = kl_ui_take_frame(scene.ui, parts, KL_FRAME_PARTS_MAX, &part_count);
			check("g6-hover-parts", need == KL_FRAME_PARTS && part_count > 0U);
			for (pi = 0U; pi < part_count; pi++) {
				kl_canvas_clip_push(&scene.canvas, &parts[pi]);
				kl_ui_begin(scene.ui, 210000ULL);
				scene_paint(&scene, &scene.canvas, scene.ui, 1);
				(void)kl_ui_end(scene.ui, 210000ULL);
				kl_canvas_clip_pop(&scene.canvas);
			}
			scene_paint(&scene, &whole_canvas, NULL, 0);
			check("g6-hover-differs-idle", memcmp(scene.pixels, idle_pixels, byte_size) != 0);
			check("g6-hover-partial-eq-whole", memcmp(scene.pixels, whole_pixels, byte_size) == 0);

			/* 2) Guide drag grab -> move -> move (old line erased + new line drawn) matches whole. */
			pn_drawn(&scene.panes, 0ULL, 200000ULL, 1);
			ev = make_button(KL_BUTTON_LEFT, 1, 222.0, 200.0, 300000ULL);
			(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
			need = kl_ui_take_frame(scene.ui, parts, KL_FRAME_PARTS_MAX, &part_count);
			check("g6-line-grab-parts", need == KL_FRAME_PARTS && part_count > 0U);
			for (pi = 0U; pi < part_count; pi++) {
				kl_canvas_clip_push(&scene.canvas, &parts[pi]);
				kl_ui_begin(scene.ui, 310000ULL);
				scene_paint(&scene, &scene.canvas, scene.ui, 1);
				(void)kl_ui_end(scene.ui, 310000ULL);
				kl_canvas_clip_pop(&scene.canvas);
			}
			scene_paint(&scene, &whole_canvas, NULL, 0);
			check("g6-line-grab-differs-idle", memcmp(scene.pixels, idle_pixels, byte_size) != 0);
			check("g6-line-grab-partial-eq-whole", memcmp(scene.pixels, whole_pixels, byte_size) == 0);

			/* Moves guide line 80 units right (disjoint 2-part damage: old line erased, new drawn). */
			ev = make_motion(302.0, 200.0, 320000ULL);
			(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
			need = kl_ui_take_frame(scene.ui, parts, KL_FRAME_PARTS_MAX, &part_count);
			check("g6-line-move-parts", need == KL_FRAME_PARTS && part_count == 2U);
			for (pi = 0U; pi < part_count; pi++) {
				kl_canvas_clip_push(&scene.canvas, &parts[pi]);
				kl_ui_begin(scene.ui, 330000ULL);
				scene_paint(&scene, &scene.canvas, scene.ui, 1);
				(void)kl_ui_end(scene.ui, 330000ULL);
				kl_canvas_clip_pop(&scene.canvas);
			}
			scene_paint(&scene, &whole_canvas, NULL, 0);
			check("g6-line-move-partial-eq-whole", memcmp(scene.pixels, whole_pixels, byte_size) == 0);

			/* Esc erases the shifted guide line cleanly via partial redraw back to idle pixels. */
			ev = make_key(KL_KEY_ESC, 1, 0U, 340000ULL);
			(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
			need = kl_ui_take_frame(scene.ui, parts, KL_FRAME_PARTS_MAX, &part_count);
			check("g6-line-esc-parts", need == KL_FRAME_PARTS && part_count > 0U);
			for (pi = 0U; pi < part_count; pi++) {
				kl_canvas_clip_push(&scene.canvas, &parts[pi]);
				kl_ui_begin(scene.ui, 350000ULL);
				scene_paint(&scene, &scene.canvas, scene.ui, 1);
				(void)kl_ui_end(scene.ui, 350000ULL);
				kl_canvas_clip_pop(&scene.canvas);
			}
			check("g6-line-esc-restores-idle-pixels", memcmp(scene.pixels, idle_pixels, byte_size) == 0);

			/* 3) Focus ring: draw focused in band clip vs whole canvas matches identically. */
			kl_ui_set_focus(scene.ui, TEST_ID_PANES, 0U);
			parts[0].x = (glass ? 224 : 220) - 6;
			parts[0].y = 0;
			parts[0].width = 12;
			parts[0].height = TEST_CANVAS_H;
			kl_canvas_clip_push(&scene.canvas, &parts[0]);
			kl_ui_begin(scene.ui, 400000ULL);
			scene_paint(&scene, &scene.canvas, scene.ui, 1);
			(void)kl_ui_end(scene.ui, 400000ULL);
			kl_canvas_clip_pop(&scene.canvas);
			kl_ui_begin(scene.ui, 400000ULL);
			scene_paint(&scene, &whole_canvas, scene.ui, 1);
			(void)kl_ui_end(scene.ui, 400000ULL);
			check("g6-focus-differs-idle", memcmp(scene.pixels, idle_pixels, byte_size) != 0);
			check("g6-focus-partial-eq-whole", memcmp(scene.pixels, whole_pixels, byte_size) == 0);

			scene_release(&scene);
		}
	}

	/* Restores default light appearance and frees pixel buffers. */
	test_appearance = KL_APPEARANCE_LIGHT;
	kl_canvas_release(&whole_canvas);
	free(whole_pixels);
	free(idle_pixels);
}

/*
 * Group 7: ui == NULL path through pn_feed, pn_parts (<=2, emptied on take,
 * merges >2 into enclosing box), PN_STOLE once on watched steal, and gap_only.
 */
static void
test_group7_null_ui(void)
{
	static const struct pn_spec left_specs[1] = {
		{ "music.pane.albums", PN_LEFT, 180, 420 }
	};
	struct test_scene scene;
	struct pn_act act;
	struct kl_rect parts[4];
	int normal[1];
	unsigned flags;
	unsigned count;

	/* Sets up a NULL-ui scene (Files style). */
	normal[0] = 220;
	check("g7-init", scene_init(&scene, left_specs, 1U, 420, 1040, 400, 8, normal, 1U, 0) == 0);
	(void)scene_frame(&scene, 100000ULL);
	check("g7-parts-initially-0", pn_parts(&scene.panes, parts, 4U) == 0U);

	/* 1) Mouse hover and drag produce identical widths and populate pn_parts. */
	memset(&act, 0, sizeof(act));
	act.kind = PN_ACT_MOTION;
	act.x = 224.0;
	act.y = 200.0;
	act.time_us = 200000ULL;
	flags = pn_feed(&scene.panes, NULL, &act);
	check("g7-hover-part", flags == PN_PART);
	count = pn_parts(&scene.panes, parts, 4U);
	check("g7-hover-parts-1", count == 1U && parts[0].width == 12 && parts[0].height == 400);
	check("g7-parts-emptied", pn_parts(&scene.panes, parts, 4U) == 0U);

	act.kind = PN_ACT_BUTTON;
	act.main_button = 1;
	act.pressed = 1;
	act.x = 224.0;
	act.y = 200.0;
	act.time_us = 210000ULL;
	flags = pn_feed(&scene.panes, NULL, &act);
	check("g7-grab-flags", flags == (PN_TOOK | PN_PART));
	(void)pn_parts(&scene.panes, parts, 4U);

	act.kind = PN_ACT_MOTION;
	act.x = 284.0;
	act.y = 200.0;
	act.time_us = 220000ULL;
	flags = pn_feed(&scene.panes, NULL, &act);
	check("g7-live-drag-whole", flags == (PN_TOOK | PN_WHOLE));
	(void)scene_frame(&scene, 220000ULL);
	check("g7-live-width-280", pn_width(&scene.panes, 0U) == 280);

	act.kind = PN_ACT_BUTTON;
	act.main_button = 1;
	act.pressed = 0;
	act.x = 284.0;
	act.y = 200.0;
	act.time_us = 230000ULL;
	(void)pn_feed(&scene.panes, NULL, &act);
	(void)pn_parts(&scene.panes, parts, 4U);
	(void)scene_frame(&scene, 230000ULL);

	/* 2) Guide mode with NULL ui: pn_parts returns 2 disjoint bands, and >2 merges into enclosing box. */
	pn_drawn(&scene.panes, 0ULL, 200000ULL, 1);
	memset(&act, 0, sizeof(act));
	act.kind = PN_ACT_BUTTON;
	act.main_button = 1;
	act.pressed = 1;
	act.x = 284.0;
	act.y = 200.0;
	act.time_us = 1000000ULL;
	(void)pn_feed(&scene.panes, NULL, &act);
	(void)pn_parts(&scene.panes, parts, 4U);
	(void)scene_frame(&scene, 1001000ULL);

	/* Single jump far right gives 2 disjoint 12-wide bands. */
	act.kind = PN_ACT_MOTION;
	act.x = 344.0;
	act.y = 200.0;
	act.time_us = 1010000ULL;
	flags = pn_feed(&scene.panes, NULL, &act);
	check("g7-guide-jump-part", flags == (PN_TOOK | PN_PART));
	count = pn_parts(&scene.panes, parts, 4U);
	check("g7-guide-2-parts", count == 2U && parts_total_area(parts, count) == 24L * 400L);

	/* Three distinct bands before taking merge into one enclosing box. */
	act.x = 384.0;
	act.time_us = 1020000ULL;
	(void)pn_feed(&scene.panes, NULL, &act);
	act.x = 224.0;
	act.time_us = 1025000ULL;
	(void)pn_feed(&scene.panes, NULL, &act);
	count = pn_parts(&scene.panes, parts, 4U);
	check("g7-guide-gt2-merged", count == 1U && parts[0].x <= 224 - 6 && parts[0].x + parts[0].width >= 384 + 6);
	act.kind = PN_ACT_ESCAPE;
	act.time_us = 1030000ULL;
	(void)pn_feed(&scene.panes, NULL, &act);
	(void)pn_parts(&scene.panes, parts, 4U);
	pn_drawn(&scene.panes, 0ULL, 5000ULL, 1);

	/* 3) Touch steal sets PN_STOLE on the stealing motion ONLY (not on subsequent motions or up). */
	memset(&act, 0, sizeof(act));
	act.kind = PN_ACT_FINGER_DOWN;
	act.finger = 7;
	act.x = 274.0;
	act.y = 200.0;
	act.time_us = 2000000ULL;
	flags = pn_feed(&scene.panes, NULL, &act);
	check("g7-watch-down-0", flags == 0U);

	act.kind = PN_ACT_FINGER_MOTION;
	act.x = 281.0;
	act.y = 203.0;
	act.time_us = 2016000ULL;
	flags = pn_feed(&scene.panes, NULL, &act);
	check("g7-steal-has-stole", (flags & (PN_TOOK | PN_STOLE)) == (PN_TOOK | PN_STOLE));
	(void)scene_frame(&scene, 2016000ULL);
	check("g7-steal-width-287", pn_width(&scene.panes, 0U) == 287);

	act.x = 300.0;
	act.y = 203.0;
	act.time_us = 2032000ULL;
	flags = pn_feed(&scene.panes, NULL, &act);
	check("g7-after-steal-no-stole", (flags & PN_TOOK) != 0U && (flags & PN_STOLE) == 0U);

	act.kind = PN_ACT_FINGER_UP;
	act.time_us = 2048000ULL;
	flags = pn_feed(&scene.panes, NULL, &act);
	check("g7-up-no-stole", (flags & PN_TOOK) != 0U && (flags & PN_STOLE) == 0U);
	(void)scene_frame(&scene, 2048000ULL);

	/* 4) gap_only=1 ignores outer finger band but grabs directly inside gap. */
	memset(&act, 0, sizeof(act));
	act.kind = PN_ACT_FINGER_DOWN;
	act.finger = 8;
	act.gap_only = 1;
	act.x = (double)pn_width(&scene.panes, 0U) - 6.0;
	act.y = 200.0;
	act.time_us = 3000000ULL;
	check("g7-gaponly-outer-down-0", pn_feed(&scene.panes, NULL, &act) == 0U);
	act.kind = PN_ACT_FINGER_MOTION;
	act.x += 12.0;
	act.time_us = 3016000ULL;
	check("g7-gaponly-outer-motion-0", pn_feed(&scene.panes, NULL, &act) == 0U && !scene.panes.dragging);
	act.kind = PN_ACT_FINGER_UP;
	act.time_us = 3032000ULL;
	(void)pn_feed(&scene.panes, NULL, &act);

	act.kind = PN_ACT_FINGER_DOWN;
	act.finger = 9;
	act.gap_only = 1;
	act.x = (double)pn_width(&scene.panes, 0U) + 4.0;
	act.y = 200.0;
	act.time_us = 3100000ULL;
	flags = pn_feed(&scene.panes, NULL, &act);
	check("g7-gaponly-inside-grabs", flags == (PN_TOOK | PN_PART) && (flags & PN_STOLE) == 0U);
	act.kind = PN_ACT_FINGER_UP;
	act.time_us = 3120000ULL;
	(void)pn_feed(&scene.panes, NULL, &act);

	scene_release(&scene);
}

/*
 * Group 8: The pointer shape the panes ask for (arrow or the left and right
 * arrows) across hovering, dragging, fingers, held buttons and hidden panes.
 */
static void
test_group8_cursor(void)
{
	static const struct pn_spec mail_specs[2] = {
		{ "mailer.pane.folders", PN_LEFT, 180, 360 },
		{ "mailer.pane.messages", PN_LEFT, 260, 600 }
	};
	struct test_scene scene;
	struct kl_window_event ev;
	struct pn_act act;
	int normal[2];

	/* Sets up Mail layout at 1180x400 with glass gap 10 (gap 0 center = 225). */
	normal[0] = 220;
	normal[1] = 340;
	check("g8-scene-init", scene_init(&scene, mail_specs, 2U, 440, 1180, 400, 10, normal, 3U, 1) == 0);
	(void)scene_frame(&scene, 1000ULL);
	check("g8-null", pn_cursor(NULL) == KL_CURSOR_ARROW);
	check("g8-untouched", pn_cursor(&scene.panes) == KL_CURSOR_ARROW);

	/* 1) A mouse over the band of a gap shows the left and right arrows. */
	ev = make_motion(225.0, 200.0, 2000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g8-hover-resize", pn_cursor(&scene.panes) == KL_CURSOR_RESIZE_WIDTH);

	/* 2) Leaving the band, and leaving the window, show the arrow again. */
	ev = make_motion(100.0, 200.0, 3000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g8-off-band-arrow", pn_cursor(&scene.panes) == KL_CURSOR_ARROW);
	ev = make_motion(225.0, 200.0, 4000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_leave(5000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g8-left-window-arrow", pn_cursor(&scene.panes) == KL_CURSOR_ARROW);

	/* 3) A drag keeps the shape while the pointer is off the band and off the window. */
	ev = make_button(KL_BUTTON_LEFT, 1, 225.0, 200.0, 100000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g8-grab-resize", pn_cursor(&scene.panes) == KL_CURSOR_RESIZE_WIDTH);
	ev = make_motion(600.0, 200.0, 101000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 102000ULL);
	check("g8-drag-off-band-resize", pn_cursor(&scene.panes) == KL_CURSOR_RESIZE_WIDTH);
	ev = make_leave(103000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g8-drag-off-window-resize", pn_cursor(&scene.panes) == KL_CURSOR_RESIZE_WIDTH);

	/* 4) Letting go away from the gap shows the arrow; letting go on it keeps the shape. */
	ev = make_motion(600.0, 200.0, 104000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_button(KL_BUTTON_LEFT, 0, 600.0, 200.0, 105000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g8-release-off-arrow", pn_cursor(&scene.panes) == KL_CURSOR_ARROW);
	(void)scene_frame(&scene, 106000ULL);
	ev = make_button(KL_BUTTON_LEFT, 1, 365.0, 200.0, 1000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_motion(275.0, 200.0, 1001000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 1002000ULL);
	ev = make_button(KL_BUTTON_LEFT, 0, 275.0, 200.0, 1003000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g8-release-on-resize", pn_width(&scene.panes, 0U) == 270 && pn_cursor(&scene.panes) == KL_CURSOR_RESIZE_WIDTH);
	(void)scene_frame(&scene, 1004000ULL);

	/* 5) Escape, lost focus and another screen coming in front end the drag's shape. */
	ev = make_button(KL_BUTTON_LEFT, 1, 275.0, 200.0, 2000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_motion(320.0, 200.0, 2001000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)scene_frame(&scene, 2002000ULL);
	ev = make_key(KL_KEY_ESC, 1, 0U, 2003000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g8-escape-arrow", !scene.panes.dragging && pn_cursor(&scene.panes) == KL_CURSOR_ARROW);
	(void)scene_frame(&scene, 2004000ULL);
	ev = make_motion(275.0, 200.0, 2005000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g8-escape-then-on-band-resize", pn_cursor(&scene.panes) == KL_CURSOR_RESIZE_WIDTH);
	ev = make_button(KL_BUTTON_LEFT, 1, 275.0, 200.0, 3000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_focus(0, 3001000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g8-focus-lost-arrow", !scene.panes.dragging && pn_cursor(&scene.panes) == KL_CURSOR_ARROW);
	(void)scene_frame(&scene, 3002000ULL);
	ev = make_button(KL_BUTTON_LEFT, 1, 275.0, 200.0, 4000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	(void)pn_let_go(&scene.panes, scene.ui);
	check("g8-let-go-arrow", !scene.panes.dragging && pn_cursor(&scene.panes) == KL_CURSOR_ARROW);
	(void)scene_frame(&scene, 4001000ULL);

	/* 6) A finger dragging a gap has no pointer to shape. */
	ev = make_touch_down(1, 275.0, 200.0, 5000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_touch_motion(1, 300.0, 200.0, 5001000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g8-finger-arrow", scene.panes.dragging && pn_cursor(&scene.panes) == KL_CURSOR_ARROW);
	ev = make_touch_up(1, 5002000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g8-finger-up-arrow", pn_cursor(&scene.panes) == KL_CURSOR_ARROW);
	(void)scene_frame(&scene, 5003000ULL);

	/* 7) A button held elsewhere crosses the gap without asking for the shape. */
	ev = make_motion(100.0, 200.0, 6000000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_button(KL_BUTTON_LEFT, 1, 100.0, 200.0, 6001000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_motion((double)pn_width(&scene.panes, 0U) + 5.0, 200.0, 6002000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g8-held-button-arrow", pn_cursor(&scene.panes) == KL_CURSOR_ARROW);
	ev = make_button(KL_BUTTON_LEFT, 0, (double)pn_width(&scene.panes, 0U) + 5.0, 200.0, 6003000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	ev = make_motion((double)pn_width(&scene.panes, 0U) + 5.0, 200.0, 6004000ULL);
	(void)feed_window_event(&scene, &ev, KL_SCALE_BASE);
	check("g8-released-on-band-resize", pn_cursor(&scene.panes) == KL_CURSOR_RESIZE_WIDTH);
	(void)scene_frame(&scene, 6005000ULL);

	/* 8) Hiding the pane whose gap the pointer rests on shows the arrow. */
	pn_layout(&scene.panes, scene.width, scene.gap, scene.normal, 2U);
	check("g8-hidden-pane-arrow", pn_cursor(&scene.panes) == KL_CURSOR_ARROW);
	scene_release(&scene);

	/* The same answer comes without kl_ui, as the file manager drives the panes. */
	check("g8-null-ui-init", scene_init(&scene, mail_specs, 2U, 440, 1180, 400, 10, normal, 3U, 0) == 0);
	(void)scene_frame(&scene, 1000ULL);
	memset(&act, 0, sizeof(act));
	act.kind = PN_ACT_MOTION;
	act.x = 225.0;
	act.y = 200.0;
	act.time_us = 2000ULL;
	(void)pn_feed(&scene.panes, NULL, &act);
	check("g8-null-ui-hover-resize", pn_cursor(&scene.panes) == KL_CURSOR_RESIZE_WIDTH);
	scene_release(&scene);
}
