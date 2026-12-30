/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the rectangle of a screen recording of a part of the
 * display (userland/desktop/wayland/record-area.c): where the eight marks,
 * the inside and the outside are, how presses move and draw it, the least
 * size, the display's edges, the even pixels, and ten thousand random drags
 * given in the units of screens of different scales.
 */

#include "record-area.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The checks made and failed. */
static unsigned checks;
static unsigned failed;

static void expect(int true_, const char *what);
static int rect_is(const struct record_area *area, int32_t x, int32_t y, uint32_t width, uint32_t height);
static void start(struct record_area *area, uint32_t width, uint32_t height);
static void drag(struct record_area *area, int32_t x, int32_t y, int32_t to_x, int32_t to_y);
static void check_begin(void);
static void check_parts(void);
static void check_moves(void);
static void check_crossing(void);
static void check_new(void);
static void check_nudge(void);
static void check_small(void);
static void check_random(void);
static uint32_t random_next(uint32_t *state);
static int inside(const struct record_area *area, int drawing);

/* Runs every check; 0 when all passed. */
int
main(void)
{
	check_begin();
	check_parts();
	check_moves();
	check_crossing();
	check_new();
	check_nudge();
	check_small();
	check_random();

	printf("wayland-record-area-host-test: %s (%u checks, %u failed)\n", failed == 0U ? "PASS" : "FAIL", checks, failed);
	return failed == 0U ? 0 : 1;
}

/* Counts one check and names a failed one. */
static void
expect(
	int true_,
	const char *what)
{
	checks++;
	if (!true_) {
		failed++;
		printf("FAIL %s\n", what);
	}
}

/* Tells whether the rectangle is at a place with sides. */
static int
rect_is(
	const struct record_area *area,
	int32_t x,
	int32_t y,
	uint32_t width,
	uint32_t height)
{
	if (area->x == x && area->y == y && area->width == width && area->height == height)
		return 1;
	printf("  rectangle %d,%d %ux%u, wanted %d,%d %ux%u\n", area->x, area->y, area->width, area->height, x, y, width, height);
	return 0;
}

/* The first rectangle of a display. */
static void
start(
	struct record_area *area,
	uint32_t width,
	uint32_t height)
{
	memset(area, 0, sizeof(*area));
	record_area_begin(area, width, height);
}

/* One press, one movement, one release, with a reach of 22. */
static void
drag(
	struct record_area *area,
	int32_t x,
	int32_t y,
	int32_t to_x,
	int32_t to_y)
{
	record_area_press(area, x, y, 22);
	record_area_move(area, to_x, to_y);
	record_area_release(area);
}

/* 60% of each side in the middle; a rectangle that fits is kept, one that does not is not. */
static void
check_begin(void)
{
	struct record_area area;

	start(&area, 1280U, 800U);
	expect(rect_is(&area, 256, 160, 768U, 480U), "the middle of 1280x800");
	area.x = 100;
	area.y = 200;
	area.width = 300U;
	area.height = 400U;
	record_area_begin(&area, 1280U, 800U);
	expect(rect_is(&area, 100, 200, 300U, 400U), "a rectangle that fits is kept");
	record_area_begin(&area, 1920U, 1080U);
	expect(rect_is(&area, 100, 200, 300U, 400U), "and on a larger display");
	record_area_begin(&area, 1024U, 576U);
	expect(rect_is(&area, 204, 116, 614U, 344U), "one that does not fit gives way to the middle");

	/* Odd sides of a display: the last pixel is left out. */
	start(&area, 1365U, 767U);
	expect(rect_is(&area, 272, 154, 818U, 458U), "even numbers on an odd display");
}

/* The eight marks within reach, the nearest of two, the inside and the outside. */
static void
check_parts(void)
{
	struct record_area area;

	/* The rectangle is x 256..1024, y 160..640. */
	start(&area, 1280U, 800U);
	expect(record_area_at(&area, 256, 160, 22) == RECORD_AREA_NW, "the top left corner");
	expect(record_area_at(&area, 640, 160, 22) == RECORD_AREA_N, "the top");
	expect(record_area_at(&area, 1024, 160, 22) == RECORD_AREA_NE, "the top right corner");
	expect(record_area_at(&area, 1024, 400, 22) == RECORD_AREA_E, "the right side");
	expect(record_area_at(&area, 1024, 640, 22) == RECORD_AREA_SE, "the bottom right corner");
	expect(record_area_at(&area, 640, 640, 22) == RECORD_AREA_S, "the bottom");
	expect(record_area_at(&area, 256, 640, 22) == RECORD_AREA_SW, "the bottom left corner");
	expect(record_area_at(&area, 256, 400, 22) == RECORD_AREA_W, "the left side");
	expect(record_area_at(&area, 234, 138, 22) == RECORD_AREA_NW, "22 pixels away");
	expect(record_area_at(&area, 278, 182, 22) == RECORD_AREA_NW, "inside the rectangle but in reach");
	expect(record_area_at(&area, 233, 160, 22) == RECORD_AREA_OUTSIDE, "23 pixels away");
	expect(record_area_at(&area, 640, 400, 22) == RECORD_AREA_INSIDE, "the middle");
	expect(record_area_at(&area, 450, 160, 22) == RECORD_AREA_INSIDE, "a side away from its mark is not grabbed");
	expect(record_area_at(&area, 450, 159, 22) == RECORD_AREA_OUTSIDE, "above the top");
	expect(record_area_at(&area, 1024, 500, 22) == RECORD_AREA_OUTSIDE, "the right edge is outside");
	expect(record_area_at(&area, 10, 10, 22) == RECORD_AREA_OUTSIDE, "far away");

	/* Marks that overlap on a small one: the nearest wins. */
	area.x = 0;
	area.y = 0;
	area.width = 128U;
	area.height = 128U;
	expect(record_area_at(&area, 40, 0, 44) == RECORD_AREA_N, "nearer the top's mark than the corner's");
	expect(record_area_at(&area, 20, 0, 44) == RECORD_AREA_NW, "nearer the corner");
}

/* Moving the whole, dragging sides and corners, the least size and the display's edges. */
static void
check_moves(void)
{
	struct record_area area;

	start(&area, 1280U, 800U);
	drag(&area, 640, 400, 741, 351);
	expect(rect_is(&area, 356, 110, 768U, 480U), "moved, on even pixels");
	drag(&area, 640, 400, 5000, 5000);
	expect(rect_is(&area, 512, 320, 768U, 480U), "no further than the bottom right");
	drag(&area, 640, 400, -5000, -5000);
	expect(rect_is(&area, 0, 0, 768U, 480U), "no further than the top left");

	start(&area, 1280U, 800U);
	drag(&area, 256, 160, 356, 210);
	expect(rect_is(&area, 356, 210, 668U, 430U), "the top left corner");
	start(&area, 1280U, 800U);
	drag(&area, 1024, 640, 1100, 700);
	expect(rect_is(&area, 256, 160, 844U, 540U), "the bottom right corner");
	start(&area, 1280U, 800U);
	drag(&area, 640, 160, 900, 61);
	expect(rect_is(&area, 256, 60, 768U, 580U), "the top alone, whatever x does");
	start(&area, 1280U, 800U);
	drag(&area, 1024, 400, 4000, 0);
	expect(rect_is(&area, 256, 160, 1024U, 480U), "the right side to the display's edge");

	/* Not below the least: 128 a side. */
	start(&area, 1280U, 800U);
	drag(&area, 1024, 400, 324, 400);
	expect(rect_is(&area, 256, 160, 128U, 480U), "the right side stops at the least width");
	start(&area, 1280U, 800U);
	drag(&area, 640, 640, 640, 200);
	expect(rect_is(&area, 256, 160, 768U, 128U), "the bottom stops at the least height");

	/* A press by itself moves nothing, and a released press moves nothing later. */
	start(&area, 1280U, 800U);
	record_area_press(&area, 256, 160, 22);
	record_area_release(&area);
	record_area_move(&area, 700, 700);
	expect(rect_is(&area, 256, 160, 768U, 480U), "no press, no movement");
}

/* A side dragged past the other one takes its place where the least fits beyond it. */
static void
check_crossing(void)
{
	struct record_area area;

	/* The left side past the right one at 1024: the rectangle is now right of it. */
	start(&area, 1280U, 800U);
	record_area_press(&area, 256, 400, 22);
	record_area_move(&area, 1156, 400);
	expect(rect_is(&area, 1024, 160, 132U, 480U) && area.grabbed == RECORD_AREA_E, "the left becomes the right");
	record_area_move(&area, 500, 400);
	expect(rect_is(&area, 500, 160, 524U, 480U) && area.grabbed == RECORD_AREA_W, "and back");
	record_area_release(&area);

	/* A corner swaps both ways. */
	start(&area, 1280U, 800U);
	record_area_press(&area, 1024, 640, 22);
	record_area_move(&area, 100, 20);
	expect(rect_is(&area, 100, 20, 156U, 140U) && area.grabbed == RECORD_AREA_NW, "the bottom right becomes the top left");
	record_area_move(&area, 100, 700);
	expect(rect_is(&area, 100, 160, 156U, 540U) && area.grabbed == RECORD_AREA_SW, "and the bottom left");
	record_area_release(&area);

	/* Without room past the other side it stays at its least. */
	start(&area, 1280U, 800U);
	area.x = 512;
	area.width = 768U;
	drag(&area, 512, 400, 3000, 400);
	expect(rect_is(&area, 1152, 160, 128U, 480U), "no room beyond the right edge");
}

/* A press outside draws a new rectangle; a small one gives way to the old. */
static void
check_new(void)
{
	struct record_area area;

	start(&area, 1280U, 800U);
	drag(&area, 10, 10, 301, 201);
	expect(rect_is(&area, 10, 10, 290U, 190U), "a new one, on even pixels");

	start(&area, 1280U, 800U);
	drag(&area, 100, 100, 1, 1);
	expect(rect_is(&area, 256, 160, 768U, 480U), "too small: the old one");

	start(&area, 1280U, 800U);
	drag(&area, 1270, 780, 200, 40);
	expect(rect_is(&area, 200, 40, 1070U, 740U), "drawn leftwards and upwards");

	start(&area, 1280U, 800U);
	record_area_press(&area, 1100, 100, 22);
	record_area_move(&area, 1150, 130);
	expect(rect_is(&area, 1100, 100, 50U, 30U), "small while it is drawn");
	record_area_move(&area, 1100, 100);
	expect(rect_is(&area, 1100, 100, 0U, 0U), "drawn back to nothing");
	record_area_release(&area);
	expect(rect_is(&area, 256, 160, 768U, 480U), "nothing leaves the old one");

	start(&area, 1280U, 800U);
	record_area_press(&area, 1100, 100, 22);
	record_area_move(&area, 1100, 100);
	expect(rect_is(&area, 256, 160, 768U, 480U), "a press that does not move draws nothing");
	record_area_release(&area);
	expect(rect_is(&area, 256, 160, 768U, 480U), "and keeps the old one");

	/* 128 is large enough; 126 is not. */
	start(&area, 1280U, 800U);
	drag(&area, 0, 0, 128, 128);
	expect(rect_is(&area, 0, 0, 128U, 128U), "the least is enough");
	start(&area, 1280U, 800U);
	drag(&area, 0, 0, 127, 300);
	expect(rect_is(&area, 256, 160, 768U, 480U), "below it is not");
}

/* The arrows: 2 or 10 pixels, never outside, nothing while pressed. */
static void
check_nudge(void)
{
	struct record_area area;

	start(&area, 1280U, 800U);
	record_area_nudge(&area, 2, 0);
	record_area_nudge(&area, 0, -10);
	expect(rect_is(&area, 258, 150, 768U, 480U), "nudged");
	record_area_nudge(&area, 5000, 5000);
	expect(rect_is(&area, 512, 320, 768U, 480U), "to the edge");
	record_area_nudge(&area, -5000, -5000);
	expect(rect_is(&area, 0, 0, 768U, 480U), "to the other edge");
	record_area_press(&area, 640, 400, 22);
	record_area_nudge(&area, 10, 10);
	expect(rect_is(&area, 0, 0, 768U, 480U), "not while pressed");
	record_area_release(&area);
}

/* A display smaller than the least gives all of itself, and keeps inside. */
static void
check_small(void)
{
	struct record_area area;

	start(&area, 101U, 80U);
	expect(rect_is(&area, 0, 0, 100U, 80U), "all of a tiny display");
	drag(&area, 50, 40, 500, 500);
	expect(rect_is(&area, 0, 0, 100U, 80U), "it has nowhere to move");
}

/*
 * Ten thousand drags of random places in the units of screens of scale 1.0,
 * 1.25 and 2.0: the rectangle stays inside the display, on even pixels, and
 * at least the least (but while a new one is drawn).
 */
static void
check_random(void)
{
	static const struct {
		uint32_t width;
		uint32_t height;
		uint32_t ui_width;
		uint32_t ui_height;
	} screens[] = {
		{ 1280U, 800U, 1280U, 800U },
		{ 1920U, 1200U, 1536U, 960U },
		{ 2880U, 1800U, 1440U, 900U },
		{ 1365U, 767U, 1365U, 767U }
	};
	struct record_area area;
	uint32_t state;
	unsigned drags;
	unsigned step;
	unsigned kind;
	int32_t x;
	int32_t y;
	int32_t reach;
	int ok;

	/* The reach of 22 units in each scale. */
	expect(record_area_pixels(22, 1280U, 1280U) == 22, "reach at 1.0");
	expect(record_area_pixels(22, 1536U, 1920U) == 27, "reach at 1.25");
	expect(record_area_pixels(22, 1440U, 2880U) == 44, "reach at 2.0");

	state = 1U;
	for (kind = 0U; kind < sizeof(screens) / sizeof(screens[0]); kind++) {
		start(&area, screens[kind].width, screens[kind].height);
		reach = record_area_pixels(22, screens[kind].ui_width, screens[kind].width);
		ok = 1;
		for (drags = 0U; drags < 2500U; drags++) {
			x = record_area_pixels((int32_t)(random_next(&state) % screens[kind].ui_width), screens[kind].ui_width, screens[kind].width);
			y = record_area_pixels((int32_t)(random_next(&state) % screens[kind].ui_height), screens[kind].ui_height, screens[kind].height);
			record_area_press(&area, x, y, reach);
			for (step = 0U; step < 3U; step++) {
				x = record_area_pixels((int32_t)(random_next(&state) % (screens[kind].ui_width + 400U)) - 200, screens[kind].ui_width, screens[kind].width);
				y = record_area_pixels((int32_t)(random_next(&state) % (screens[kind].ui_height + 400U)) - 200, screens[kind].ui_height, screens[kind].height);
				record_area_move(&area, x, y);
				if (!inside(&area, area.holding == 2U))
					ok = 0;
			}
			record_area_release(&area);
			if (!inside(&area, 0))
				ok = 0;
			record_area_nudge(&area, (int32_t)(random_next(&state) % 21U) - 10, (int32_t)(random_next(&state) % 21U) - 10);
			if (!inside(&area, 0))
				ok = 0;
		}
		expect(ok, "every drag keeps the rectangle inside, even and large enough");
	}
}

/* A small generator, the same on every host. */
static uint32_t
random_next(
	uint32_t *state)
{
	*state = *state * 1103515245U + 12345U;
	return *state >> 8;
}

/* Tells whether the rectangle is inside the display on even pixels and, but while drawn, at least the least. */
static int
inside(
	const struct record_area *area,
	int drawing)
{
	if (area->x < 0 || area->y < 0)
		return 0;
	if ((uint32_t)area->x + area->width > (area->display_width & ~1U) ||
	    (uint32_t)area->y + area->height > (area->display_height & ~1U))
		return 0;
	if ((area->x % 2) != 0 || (area->y % 2) != 0 || (area->width % 2U) != 0U || (area->height % 2U) != 0U)
		return 0;
	if (!drawing && (area->width < RECORD_AREA_LEAST || area->height < RECORD_AREA_LEAST))
		return 0;
	return 1;
}
