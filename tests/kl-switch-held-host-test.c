/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for kl_switch() with and without KL_SWITCH_HELD.
 */

#include "internal.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static unsigned stub_hit;
static int stub_activate;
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
	return stub_activate;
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
	(void)code;
	(void)modifiers;
	return 0;
}

void
kl_ui_pointer(
	const struct kl_ui *ui,
	double *x,
	double *y)
{
	(void)ui;
	if (x != NULL)
		*x = 0.0;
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
	int on;
	int ret;
	int x;
	float off_x;
	float on_x;

	memset(&theme, 0, sizeof(theme));
	theme.switch_width = 44;
	theme.switch_height = 24;
	theme.track = KL_RGB(0xcccccc);
	theme.accent = KL_RGB(0x0066cc);

	memset(&style, 0, sizeof(style));
	style.theme = &theme;

	x = 100;
	off_x = (float)x + 12.0f;
	on_x = (float)(x + theme.switch_width) - 12.0f;

	/* (a) Without KL_SWITCH_HELD: click flips *on and draws the flipped side. */
	stub_hit = KL_HIT_CLICKED;
	stub_activate = 0;
	on = 0;
	circle_calls = 0;
	ret = kl_switch(NULL, &style, 1U, x, 20, &on, 0U);
	assert(ret == 1);
	assert(on == 1);
	assert(circle_calls == 1);
	assert(fabsf(last_circle_x - on_x) < 0.01f);

	on = 1;
	circle_calls = 0;
	ret = kl_switch(NULL, &style, 1U, x, 20, &on, 0U);
	assert(ret == 1);
	assert(on == 0);
	assert(circle_calls == 1);
	assert(fabsf(last_circle_x - off_x) < 0.01f);

	/* (b) With KL_SWITCH_HELD: click keeps *on as given and draws the given side. */
	on = 0;
	circle_calls = 0;
	ret = kl_switch(NULL, &style, 1U, x, 20, &on, KL_SWITCH_HELD);
	assert(ret == 1);
	assert(on == 0);
	assert(circle_calls == 1);
	assert(fabsf(last_circle_x - off_x) < 0.01f);

	on = 1;
	circle_calls = 0;
	ret = kl_switch(NULL, &style, 1U, x, 20, &on, KL_SWITCH_HELD);
	assert(ret == 1);
	assert(on == 1);
	assert(circle_calls == 1);
	assert(fabsf(last_circle_x - on_x) < 0.01f);

	/* (c) Without click: neither flips nor returns 1. */
	stub_hit = 0U;
	on = 1;
	circle_calls = 0;
	ret = kl_switch(NULL, &style, 1U, x, 20, &on, 0U);
	assert(ret == 0);
	assert(on == 1);
	assert(circle_calls == 1);
	assert(fabsf(last_circle_x - on_x) < 0.01f);

	on = 0;
	circle_calls = 0;
	ret = kl_switch(NULL, &style, 1U, x, 20, &on, KL_SWITCH_HELD);
	assert(ret == 0);
	assert(on == 0);
	assert(circle_calls == 1);
	assert(fabsf(last_circle_x - off_x) < 0.01f);

	printf("kl-switch-held-host-test: PASS\n");
	return 0;
}
