/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for kl_slider_flags() with and without KL_SLIDER_HELD.
 */

#include "internal.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static unsigned stub_hit;
static float stub_pointer_x;
static uint32_t stub_keys[4];
static int stub_key_count;
static int key_calls;
static int widget_calls;
static float last_circle_x;
static int circle_calls;

/* Stubs for ui.c and canvas.c symbols referenced by widgets.c. */
unsigned
keiui_ui_widget(
	struct kl_ui *ui,
	uint32_t id,
	uint32_t index,
	const struct kl_rect *rect,
	unsigned flags)
{
	(void)ui;
	(void)id;
	(void)index;
	(void)rect;
	(void)flags;
	widget_calls++;
	return stub_hit;
}

int
keiui_ui_take_activate(
	struct kl_ui *ui,
	uint32_t id,
	uint32_t index)
{
	(void)ui;
	(void)id;
	(void)index;
	return 0;
}

int
keiui_ui_focus_ring(
	const struct kl_ui *ui)
{
	(void)ui;
	return 0;
}

int
keiui_ui_take_key(
	struct kl_ui *ui,
	uint32_t id,
	uint32_t index,
	keiui_wants_key wants,
	uint32_t *code,
	unsigned *modifiers)
{
	(void)ui;
	(void)id;
	(void)index;
	(void)wants;
	if (stub_key_count <= 0)
		return 0;
	key_calls++;
	*code = stub_keys[--stub_key_count];
	*modifiers = 0U;
	return 1;
}

void
kl_ui_pointer(
	const struct kl_ui *ui,
	double *x,
	double *y)
{
	(void)ui;
	if (x != NULL)
		*x = (double)stub_pointer_x;
	if (y != NULL)
		*y = 0.0;
}

void
kl_canvas_round(
	struct kl_canvas *canvas,
	float x,
	float y,
	float width,
	float height,
	float radius,
	kl_color color)
{
	(void)canvas;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)radius;
	(void)color;
}

void
kl_canvas_round_border(
	struct kl_canvas *canvas,
	float x,
	float y,
	float width,
	float height,
	float radius,
	float thickness,
	kl_color color)
{
	(void)canvas;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)radius;
	(void)thickness;
	(void)color;
}

void
kl_canvas_ring(
	struct kl_canvas *canvas,
	float cx,
	float cy,
	float radius,
	float thickness,
	float fraction,
	kl_color color)
{
	(void)canvas;
	(void)cx;
	(void)cy;
	(void)radius;
	(void)thickness;
	(void)fraction;
	(void)color;
}

void
kl_canvas_circle(
	struct kl_canvas *canvas,
	float cx,
	float cy,
	float radius,
	kl_color color)
{
	(void)canvas;
	(void)cy;
	(void)radius;
	(void)color;
	last_circle_x = cx;
	circle_calls++;
}

kl_color
kl_color_mix(
	kl_color a,
	kl_color b,
	float t)
{
	(void)b;
	(void)t;
	return a;
}

kl_color
kl_theme_choose(
	kl_color light,
	kl_color dark)
{
	(void)dark;
	return light;
}

int
kl_text_width(
	struct kl_text *text,
	const char *s,
	size_t length,
	unsigned size,
	int bold)
{
	(void)text;
	(void)s;
	(void)length;
	(void)size;
	(void)bold;
	return 0;
}

int
kl_text_draw(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *s,
	size_t length,
	unsigned pixels,
	int bold,
	kl_color color)
{
	(void)text;
	(void)canvas;
	(void)x;
	(void)baseline;
	(void)s;
	(void)length;
	(void)pixels;
	(void)bold;
	(void)color;
	return 0;
}

int
kl_text_center(
	unsigned pixels,
	int top,
	int height)
{
	(void)pixels;
	(void)top;
	(void)height;
	return 0;
}

void
kl_icon_draw(
	struct kl_canvas *canvas,
	enum kl_icon icon,
	float x,
	float y,
	float size,
	kl_color color)
{
	(void)canvas;
	(void)icon;
	(void)x;
	(void)y;
	(void)size;
	(void)color;
}

int
main(void)
{
	struct kl_theme theme;
	struct kl_style style;
	struct kl_rect rect;
	double value;
	int ret;
	float left;
	float right;

	memset(&theme, 0, sizeof(theme));
	theme.track = KL_RGB(0xcccccc);
	theme.accent = KL_RGB(0x0066cc);

	memset(&style, 0, sizeof(style));
	style.theme = &theme;

	/* A track of 300 between the knob's radius at each end: left 109, right 409 (the knob's radius is 9). */
	rect.x = 100;
	rect.y = 20;
	rect.width = 318;
	rect.height = 20;
	left = (float)rect.x + 9.0f;
	right = (float)(rect.x + rect.width) - 9.0f;

	/* (a) Without KL_SLIDER_HELD: a press moves *value to the pointer and draws the knob there. */
	stub_hit = KL_HIT_ACTIVE | KL_HIT_CLICKED;
	stub_pointer_x = left + (right - left) * 0.75f;
	stub_key_count = 0;
	value = 0.25;
	circle_calls = 0;
	ret = kl_slider_flags(NULL, &style, 1U, &rect, 0.0, 1.0, 0.0, &value, 0U);
	assert(ret == 1);
	assert(fabs(value - 0.75) < 0.001);
	assert(circle_calls >= 1);
	assert(fabsf(last_circle_x - stub_pointer_x) < 0.01f);

	/* (b) With KL_SLIDER_HELD: the same press leaves *value and draws the given place; reports 0. */
	value = 0.25;
	circle_calls = 0;
	ret = kl_slider_flags(NULL, &style, 1U, &rect, 0.0, 1.0, 0.0, &value, KL_SLIDER_HELD);
	assert(ret == 0);
	assert(value == 0.25);
	assert(circle_calls >= 1);
	assert(fabsf(last_circle_x - (left + (right - left) * 0.25f)) < 0.01f);

	/* (c) The frame after a release (held and clicked, the pointer elsewhere) shows the page's value, not the pointer. */
	stub_hit = KL_HIT_ACTIVE;
	stub_pointer_x = right;
	value = 0.5;
	circle_calls = 0;
	ret = kl_slider_flags(NULL, &style, 1U, &rect, 0.0, 1.0, 0.0, &value, KL_SLIDER_HELD);
	assert(ret == 0);
	assert(value == 0.5);
	assert(fabsf(last_circle_x - (left + (right - left) * 0.5f)) < 0.01f);

	/* (d) Keys: without KL_SLIDER_HELD the Right key steps *value; with it the key is taken and *value stays. */
	stub_hit = 0U;
	stub_keys[0] = KL_KEY_RIGHT;
	stub_key_count = 1;
	value = 0.5;
	ret = kl_slider_flags(NULL, &style, 1U, &rect, 0.0, 1.0, 0.0, &value, 0U);
	assert(ret == 1);
	assert(value > 0.5);
	assert(stub_key_count == 0);

	stub_keys[0] = KL_KEY_END;
	stub_key_count = 1;
	key_calls = 0;
	value = 0.5;
	ret = kl_slider_flags(NULL, &style, 1U, &rect, 0.0, 1.0, 0.0, &value, KL_SLIDER_HELD);
	assert(ret == 0);
	assert(value == 0.5);
	assert(key_calls == 1);
	assert(stub_key_count == 0);
	assert(fabsf(last_circle_x - (left + (right - left) * 0.5f)) < 0.01f);

	/* (e) The record is made as before (the hover and the focus), and a disabled one with KL_SLIDER_HELD makes none. */
	widget_calls = 0;
	value = 0.5;
	ret = kl_slider_flags(NULL, &style, 1U, &rect, 0.0, 1.0, 0.0, &value, KL_SLIDER_HELD);
	assert(ret == 0);
	assert(widget_calls == 1);

	widget_calls = 0;
	stub_hit = KL_HIT_ACTIVE | KL_HIT_CLICKED;
	stub_pointer_x = right;
	ret = kl_slider_flags(NULL, &style, 1U, &rect, 0.0, 1.0, 0.0, &value, KL_SLIDER_HELD | KL_BUTTON_DISABLED);
	assert(ret == 0);
	assert(value == 0.5);
	assert(widget_calls == 0);

	printf("kl-slider-held-host-test: PASS\n");
	return 0;
}
