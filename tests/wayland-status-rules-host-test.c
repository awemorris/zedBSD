/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the measures of the system indicator's popup
 * (userland/desktop/wayland/status-rules.c): its size and place, its panes,
 * the scrolling, the tiles, the sliders, what a drag means and the order of
 * the keyboard's focus.
 *
 * The expected values are worked out by hand from the measures written in
 * status-rules.h (the comments show the arithmetic), not taken from what the
 * code prints.
 */

#include "userland/desktop/wayland/status-rules.c"

#include <stdio.h>
#include <string.h>

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check_int(long long got, long long want, const char *name);
static void check_rect(const struct kwl_status_rect *rect, int32_t x, int32_t y, int32_t width, int32_t height, const char *name);
static void check_area(const struct kwl_status_area *area, int32_t x, int32_t y, int32_t width, int32_t top, int32_t height, const char *name);
static void shape_make(struct kwl_status_shape *shape, int32_t width, int32_t height, unsigned top_page, unsigned mark, unsigned split, unsigned cards, int32_t first, int32_t second);
static void case_width(void);
static void case_contents_width(void);
static void case_place_lower(void);
static void case_place_upper(void);
static void case_place_mark(void);
static void case_place_right(void);
static void case_place_narrow(void);
static void case_place_narrow_top(void);
static void case_place_short(void);
static void case_limits(void);
static void case_area(void);
static void case_area_stacked(void);
static void case_scroll(void);
static void case_tiles(void);
static void case_slider(void);
static void case_drag(void);
static void case_pad(void);
static void case_focus(void);

int
main(void)
{
	case_width();
	case_contents_width();
	case_place_lower();
	case_place_upper();
	case_place_mark();
	case_place_right();
	case_place_narrow();
	case_place_narrow_top();
	case_place_short();
	case_limits();
	case_area();
	case_area_stacked();
	case_scroll();
	case_tiles();
	case_slider();
	case_drag();
	case_pad();
	case_focus();

	printf("status-rules host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	printf("PASS\n");
	return 0;
}

/*
 * Records the check that a number is the wanted one.
 */
static void
check_int(
	long long got,
	long long want,
	const char *name)
{
	checks++;
	if (got == want) {
		printf("ok: %s\n", name);
		return;
	}

	failures++;
	printf("FAIL: %s: got %lld, want %lld\n", name, got, want);
}

/*
 * Records the check that a rectangle is the wanted one.
 */
static void
check_rect(
	const struct kwl_status_rect *rect,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height,
	const char *name)
{
	checks++;
	if (rect->x == x && rect->y == y && rect->width == width && rect->height == height) {
		printf("ok: %s\n", name);
		return;
	}

	failures++;
	printf("FAIL: %s: got {%d,%d,%d,%d}, want {%d,%d,%d,%d}\n", name, rect->x, rect->y, rect->width, rect->height, x, y, width, height);
}

/*
 * Records the check that a pane's area is the wanted one.
 */
static void
check_area(
	const struct kwl_status_area *area,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t top,
	int32_t height,
	const char *name)
{
	checks++;
	if (area->x == x && area->y == y && area->width == width && area->top == top && area->height == height) {
		printf("ok: %s\n", name);
		return;
	}

	failures++;
	printf("FAIL: %s: got {%d,%d,%d,%d,%d}, want {%d,%d,%d,%d,%d}\n", name, area->x, area->y, area->width, area->top, area->height, x, y, width, top, height);
}

/*
 * Fills a shape: an output at 0,0, a bar's bottom at 48 and a right edge at
 * the output's own less 8.
 */
static void
shape_make(
	struct kwl_status_shape *shape,
	int32_t width,
	int32_t height,
	unsigned top_page,
	unsigned mark,
	unsigned split,
	unsigned cards,
	int32_t first,
	int32_t second)
{
	memset(shape, 0, sizeof(*shape));
	shape->output.width = width;
	shape->output.height = height;
	shape->top = 48;
	shape->right = width - 8;
	shape->top_page = top_page;
	shape->mark = mark;
	shape->split = split;
	shape->cards = cards;
	shape->heights[0] = first;
	shape->heights[1] = second;
}

/*
 * The popup is 600 wide, or the output less 16, never less than 1.
 */
static void
case_width(void)
{
	check_int(kwl_status_width(1600), 600, "width of a 1600 output");
	check_int(kwl_status_width(616), 600, "width of a 616 output");
	check_int(kwl_status_width(615), 599, "width of a 615 output");
	check_int(kwl_status_width(500), 484, "width of a 500 output");
	check_int(kwl_status_width(400), 384, "width of a 400 output");
	check_int(kwl_status_width(17), 1, "width of a 17 output");
	check_int(kwl_status_width(16), 1, "width of a 16 output");
	check_int(kwl_status_width(0), 1, "width of a 0 output");
}

/*
 * The width of a pane's contents: 32 of padding off the popup, split in two
 * with 12 between them from 480 up, and 12 off again for a card.
 */
static void
case_contents_width(void)
{
	/* One pane: 600 - 32 = 568, a card's 556. */
	check_int(kwl_status_contents_width(600, KWL_STATUS_ONE, 0U, 0U), 568, "one pane");
	check_int(kwl_status_contents_width(600, KWL_STATUS_ONE, 1U, 0U), 556, "one pane in a card");

	/* Side: 236 and 568 - 236 - 12 = 320. */
	check_int(kwl_status_contents_width(600, KWL_STATUS_SIDE, 0U, 0U), 236, "side, left");
	check_int(kwl_status_contents_width(600, KWL_STATUS_SIDE, 0U, 1U), 320, "side, right");
	check_int(kwl_status_contents_width(600, KWL_STATUS_SIDE, 1U, 0U), 224, "side, left card");
	check_int(kwl_status_contents_width(600, KWL_STATUS_SIDE, 1U, 1U), 308, "side, right card");

	/* Halves: (568 - 12) / 2 = 278; of 567, 277 and the rest, 278. */
	check_int(kwl_status_contents_width(600, KWL_STATUS_HALF, 0U, 0U), 278, "half, left");
	check_int(kwl_status_contents_width(600, KWL_STATUS_HALF, 0U, 1U), 278, "half, right");
	check_int(kwl_status_contents_width(599, KWL_STATUS_HALF, 0U, 0U), 277, "odd half, left");
	check_int(kwl_status_contents_width(599, KWL_STATUS_HALF, 0U, 1U), 278, "odd half, right");
	check_int(kwl_status_contents_width(600, KWL_STATUS_HALF, 1U, 1U), 266, "half, right card");

	/* At 480 the panes still stand side by side; at 479 each has the whole width. */
	check_int(kwl_status_contents_width(480, KWL_STATUS_SIDE, 0U, 0U), 236, "480 side, left");
	check_int(kwl_status_contents_width(480, KWL_STATUS_SIDE, 0U, 1U), 200, "480 side, right");
	check_int(kwl_status_contents_width(479, KWL_STATUS_SIDE, 0U, 0U), 447, "479 side, left");
	check_int(kwl_status_contents_width(479, KWL_STATUS_SIDE, 0U, 1U), 447, "479 side, right");
	check_int(kwl_status_contents_width(479, KWL_STATUS_HALF, 1U, 1U), 435, "479 half card");
	check_int(kwl_status_contents_width(400, KWL_STATUS_SIDE, 0U, 0U), 368, "400 side, left");

	/* Never less than 1. */
	check_int(kwl_status_contents_width(1, KWL_STATUS_ONE, 0U, 0U), 1, "width 1");
	check_int(kwl_status_contents_width(44, KWL_STATUS_ONE, 1U, 0U), 1, "width 44 in a card");
}

/*
 * A lower page: head, 8, the view of 214; the design's own example.
 *
 * Box: width 600, right 1592, so x 992; y 48 + 6 = 54.  Head at 54 + 16 =
 * 70, view at 70 + 38 + 8 = 116, height 16 + 46 + 214 + 16 = 292.  Panes:
 * 236 and, from 1008 + 236 + 12 = 1256, 320.  Limits: 300 + 12 - 214 = 98,
 * and 180 + 12 - 214 < 0.
 */
static void
case_place_lower(void)
{
	struct kwl_status_shape shape;
	struct kwl_status_frame frame;

	shape_make(&shape, 1600, 1000, 0U, 0U, KWL_STATUS_SIDE, 1U, 300, 180);
	kwl_status_place(&frame, &shape);

	check_rect(&frame.box, 992, 54, 600, 292, "lower box");
	check_int(frame.mark.height, 0, "lower page without the mark");
	check_rect(&frame.head, 1008, 70, 568, 38, "lower head");
	check_rect(&frame.view, 1008, 116, 568, 214, "lower view");
	check_int(frame.foot.height, 0, "lower page has no foot");
	check_rect(&frame.panes[0], 1008, 116, 236, 214, "lower left pane");
	check_rect(&frame.panes[1], 1256, 116, 320, 214, "lower right pane");
	check_int(frame.pane_count, 2, "lower pane count");
	check_int(frame.stacked, 0, "lower not stacked");
	check_int(frame.inset, 6, "cards inset");
	check_int(frame.limits[0], 98, "lower left limit");
	check_int(frame.limits[1], 0, "lower right limit");

	/* Halves: 278 each, the right one from 1008 + 278 + 12 = 1298. */
	shape_make(&shape, 1600, 1000, 0U, 0U, KWL_STATUS_HALF, 0U, 0, 0);
	kwl_status_place(&frame, &shape);
	check_rect(&frame.panes[0], 1008, 116, 278, 214, "half left pane");
	check_rect(&frame.panes[1], 1298, 116, 278, 214, "half right pane");
	check_int(frame.inset, 0, "no cards, no inset");

	/* One pane takes the view. */
	shape_make(&shape, 1600, 1000, 0U, 0U, KWL_STATUS_ONE, 1U, 100, 0);
	kwl_status_place(&frame, &shape);
	check_rect(&frame.panes[0], 1008, 116, 568, 214, "single pane");
	check_int(frame.pane_count, 1, "one pane count");
	check_int(frame.limits[1], 0, "one pane, no second limit");
}

/*
 * A top page: the view of 210, then 16 and the foot of 34, no head.  Box
 * height 16 + 210 + 16 + 34 + 16 = 292; the foot at 70 + 210 + 16 = 296.
 */
static void
case_place_upper(void)
{
	struct kwl_status_shape shape;
	struct kwl_status_frame frame;

	shape_make(&shape, 1600, 1000, 1U, 0U, KWL_STATUS_ONE, 0U, 200, 0);
	kwl_status_place(&frame, &shape);

	check_rect(&frame.box, 992, 54, 600, 292, "top box");
	check_int(frame.head.height, 0, "top page has no head");
	check_rect(&frame.view, 1008, 70, 568, 210, "top view");
	check_rect(&frame.foot, 1008, 296, 568, 34, "top foot");
	check_rect(&frame.panes[0], 1008, 70, 568, 210, "top pane");
	check_int(frame.limits[0], 0, "top limit");

	/* A wide top page keeps 210 and scrolls: 400 - 210 = 190. */
	shape_make(&shape, 1600, 1000, 1U, 0U, KWL_STATUS_ONE, 0U, 400, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 210, "wide top view keeps 210");
	check_int(frame.limits[0], 190, "wide top limit");

	/* A top page of two halves stands side by side. */
	shape_make(&shape, 1600, 1000, 1U, 0U, KWL_STATUS_HALF, 1U, 86, 198);
	kwl_status_place(&frame, &shape);
	check_rect(&frame.panes[0], 1008, 70, 278, 210, "news left pane");
	check_rect(&frame.panes[1], 1298, 70, 278, 210, "news right pane");
	check_int(frame.limits[1], 0, "news right limit");
}

/*
 * The recording mark: 30 high at the top, then 8; all below moves by 38.
 */
static void
case_place_mark(void)
{
	struct kwl_status_shape shape;
	struct kwl_status_frame frame;

	shape_make(&shape, 1600, 1000, 0U, 1U, KWL_STATUS_SIDE, 1U, 0, 0);
	kwl_status_place(&frame, &shape);
	check_rect(&frame.box, 992, 54, 600, 330, "marked box");
	check_rect(&frame.mark, 1008, 70, 568, 30, "the mark");
	check_rect(&frame.head, 1008, 108, 568, 38, "marked head");
	check_rect(&frame.view, 1008, 154, 568, 214, "marked view");
	check_rect(&frame.panes[1], 1256, 154, 320, 214, "marked right pane");

	shape_make(&shape, 1600, 1000, 1U, 1U, KWL_STATUS_ONE, 0U, 0, 0);
	kwl_status_place(&frame, &shape);
	check_rect(&frame.view, 1008, 108, 568, 210, "marked top view");
	check_rect(&frame.foot, 1008, 334, 568, 34, "marked foot");
	check_int(frame.box.height, 330, "marked top box");
}

/*
 * The right edge stays within the output less 8, the left one within it
 * plus 8; an edge of 0 or less is the output's.
 */
static void
case_place_right(void)
{
	struct kwl_status_shape shape;
	struct kwl_status_frame frame;

	shape_make(&shape, 1600, 1000, 0U, 0U, KWL_STATUS_ONE, 0U, 0, 0);

	shape.right = 1592;
	kwl_status_place(&frame, &shape);
	check_int(frame.box.x, 992, "right at the edge");

	shape.right = 1593;
	kwl_status_place(&frame, &shape);
	check_int(frame.box.x, 992, "right past the edge");

	shape.right = 2000;
	kwl_status_place(&frame, &shape);
	check_int(frame.box.x, 992, "right far past the edge");

	shape.right = 1591;
	kwl_status_place(&frame, &shape);
	check_int(frame.box.x, 991, "right inside the edge");

	shape.right = 0;
	kwl_status_place(&frame, &shape);
	check_int(frame.box.x, 992, "right of 0");

	shape.right = -5;
	kwl_status_place(&frame, &shape);
	check_int(frame.box.x, 992, "right below 0");

	shape.right = 700;
	kwl_status_place(&frame, &shape);
	check_int(frame.box.x, 100, "right under an island");

	shape.right = 608;
	kwl_status_place(&frame, &shape);
	check_int(frame.box.x, 8, "right that just fits");

	shape.right = 607;
	kwl_status_place(&frame, &shape);
	check_int(frame.box.x, 8, "right that runs off the left");

	/* A second output to the right and lower: the bar's bottom is given in the plane. */
	shape.output.x = 1600;
	shape.output.y = 100;
	shape.output.height = 900;
	shape.top = 148;
	shape.right = 0;
	kwl_status_place(&frame, &shape);
	check_int(frame.box.x, 2592, "second output, x");
	check_int(frame.box.y, 154, "second output, y");
	shape.right = 1700;
	kwl_status_place(&frame, &shape);
	check_int(frame.box.x, 1608, "second output, left margin");
}

/*
 * Narrower than 480: two panes are stacked and scroll as one, and the view
 * is as tall as the contents (at least a page's own).
 */
static void
case_place_narrow(void)
{
	struct kwl_status_shape shape;
	struct kwl_status_frame frame;

	/* Output 400: popup 384 at 8, panes 352 wide, 312 and 192 tall, 12 between; 516 in all. */
	shape_make(&shape, 400, 1000, 0U, 0U, KWL_STATUS_SIDE, 1U, 300, 180);
	kwl_status_place(&frame, &shape);
	check_rect(&frame.box, 8, 54, 384, 594, "stacked box");
	check_int(frame.stacked, 1, "stacked");
	check_rect(&frame.view, 24, 116, 352, 516, "stacked view");
	check_rect(&frame.panes[0], 24, 116, 352, 312, "stacked first pane");
	check_rect(&frame.panes[1], 24, 440, 352, 192, "stacked second pane");
	check_int(frame.limits[0], 0, "stacked fits");
	check_int(frame.limits[1], 0, "stacked second limit");

	/* Little in them: 62 + 12 + 52 = 126, so the view stays 214. */
	shape_make(&shape, 400, 1000, 0U, 0U, KWL_STATUS_SIDE, 1U, 50, 40);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 214, "stacked low view");
	check_rect(&frame.panes[1], 24, 190, 352, 52, "stacked low second pane");

	/* One pane on a narrow lower page: 300 + 12 = 312 and no scrolling. */
	shape_make(&shape, 400, 1000, 0U, 0U, KWL_STATUS_ONE, 1U, 300, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.stacked, 0, "one pane is never stacked");
	check_int(frame.view.height, 312, "narrow single view");
	check_int(frame.limits[0], 0, "narrow single limit");

	/* The popup's width, not the output's, decides: 496 gives 480, 495 gives 479. */
	shape_make(&shape, 496, 1000, 0U, 0U, KWL_STATUS_ONE, 0U, 300, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.box.width, 480, "popup of 480");
	check_int(frame.view.height, 214, "480 keeps the page's height");
	check_int(frame.limits[0], 86, "480 scrolls");
	shape_make(&shape, 495, 1000, 0U, 0U, KWL_STATUS_ONE, 0U, 300, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.box.width, 479, "popup of 479");
	check_int(frame.view.height, 300, "479 grows with the contents");
	check_int(frame.limits[0], 0, "479 does not scroll");

	shape_make(&shape, 496, 1000, 0U, 0U, KWL_STATUS_SIDE, 0U, 0, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.stacked, 0, "480 stands side by side");
	check_rect(&frame.panes[1], 272, 116, 200, 214, "480 right pane");
	shape_make(&shape, 495, 1000, 0U, 0U, KWL_STATUS_SIDE, 0U, 0, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.stacked, 1, "479 is stacked");
}

/*
 * A narrow top page grows with its contents too, from 210: one pane's, or
 * two stacked ones'.
 */
static void
case_place_narrow_top(void)
{
	struct kwl_status_shape shape;
	struct kwl_status_frame frame;

	/* One pane without a card: 400 as it is. */
	shape_make(&shape, 400, 1000, 1U, 0U, KWL_STATUS_ONE, 0U, 400, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 400, "narrow top view");
	check_int(frame.limits[0], 0, "narrow top limit");
	check_rect(&frame.foot, 24, 486, 352, 34, "narrow foot");
	shape_make(&shape, 400, 1000, 1U, 0U, KWL_STATUS_ONE, 0U, 100, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 210, "narrow low top view");

	/* One card alone: 250 + 12 = 262, and 190 + 12 = 202 stays 210. */
	shape_make(&shape, 400, 1000, 1U, 0U, KWL_STATUS_ONE, 1U, 250, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 262, "narrow single card");
	check_int(frame.limits[0], 0, "narrow single card does not scroll");
	shape_make(&shape, 400, 1000, 1U, 0U, KWL_STATUS_ONE, 1U, 190, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 210, "narrow low single card");
	check_int(frame.limits[0], 0, "narrow low single card limit");

	/* Two cards stacked: 98 + 12 + 210 = 320, box 16 + 320 + 16 + 34 + 16 = 402. */
	shape_make(&shape, 400, 1000, 1U, 0U, KWL_STATUS_HALF, 1U, 86, 198);
	kwl_status_place(&frame, &shape);
	check_int(frame.stacked, 1, "narrow top stacked");
	check_rect(&frame.box, 8, 54, 384, 402, "narrow stacked top box");
	check_rect(&frame.view, 24, 70, 352, 320, "narrow stacked top view");
	check_rect(&frame.panes[0], 24, 70, 352, 98, "narrow top first card");
	check_rect(&frame.panes[1], 24, 180, 352, 210, "narrow top second card");
	check_rect(&frame.foot, 24, 406, 352, 34, "narrow stacked foot");
	check_int(frame.limits[0], 0, "narrow stacked top fits");

	/* Little in them: 32 + 12 + 32 = 76, so 210. */
	shape_make(&shape, 400, 1000, 1U, 0U, KWL_STATUS_HALF, 1U, 20, 20);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 210, "narrow low stacked top view");

	/* On a low screen 352 - 54 - 82 = 216 of the 320 are seen. */
	shape_make(&shape, 400, 360, 1U, 0U, KWL_STATUS_HALF, 1U, 86, 198);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 216, "short narrow top view");
	check_int(frame.limits[0], 104, "short narrow top limit");
}

/*
 * A low output: only the view gives way, down to 60.
 *
 * A lower page has 16 + 46 + 16 = 78 round its view, a marked one 116, a
 * top page 16 + 16 + 34 + 16 = 82; the box starts at 54 and should end 8
 * above the output's bottom.
 */
static void
case_place_short(void)
{
	struct kwl_status_shape shape;
	struct kwl_status_frame frame;

	/* 200 % on a small screen: 640x360 holds the page as it is. */
	shape_make(&shape, 640, 360, 0U, 0U, KWL_STATUS_SIDE, 1U, 300, 180);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 214, "360 holds a page");
	check_int(frame.box.y + frame.box.height <= 360 - 8, 1, "360 keeps the box in");

	/* With the mark the view is 352 - 54 - 116 = 182. */
	shape_make(&shape, 640, 360, 0U, 1U, KWL_STATUS_SIDE, 1U, 300, 180);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 182, "360 marked view");
	check_int(frame.box.y + frame.box.height, 352, "360 marked bottom");
	check_int(frame.panes[0].height, 182, "panes follow the view");
	check_int(frame.limits[0], 130, "360 marked left limit");
	check_int(frame.limits[1], 10, "360 marked right limit");

	/* Stacked on 400x360: the view is 352 - 54 - 78 = 220 of the 516. */
	shape_make(&shape, 400, 360, 0U, 0U, KWL_STATUS_SIDE, 1U, 300, 180);
	kwl_status_place(&frame, &shape);
	check_rect(&frame.box, 8, 54, 384, 298, "short stacked box");
	check_int(frame.view.height, 220, "short stacked view");
	check_int(frame.limits[0], 296, "short stacked limit");
	check_int(frame.limits[1], 0, "short stacked second limit");

	/* One step each side of a whole page. */
	shape_make(&shape, 1600, 354, 0U, 0U, KWL_STATUS_ONE, 0U, 0, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 214, "354 high");
	shape_make(&shape, 1600, 353, 0U, 0U, KWL_STATUS_ONE, 0U, 0, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 213, "353 high");
	shape_make(&shape, 1600, 353, 1U, 0U, KWL_STATUS_ONE, 0U, 0, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 209, "353 high, top page");

	/* Never below 60, though the box then runs past the screen. */
	shape_make(&shape, 1600, 201, 0U, 0U, KWL_STATUS_ONE, 0U, 0, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 61, "201 high");
	shape_make(&shape, 1600, 200, 0U, 0U, KWL_STATUS_ONE, 0U, 0, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 60, "200 high");
	shape_make(&shape, 1600, 100, 0U, 0U, KWL_STATUS_ONE, 0U, 0, 0);
	kwl_status_place(&frame, &shape);
	check_int(frame.view.height, 60, "100 high");
	check_int(frame.box.height, 138, "100 high box");
}

/*
 * A pane lower than what is seen does not scroll.
 */
static void
case_limits(void)
{
	struct kwl_status_shape shape;
	struct kwl_status_frame frame;

	/* 202 + 12 = 214 fits, 203 leaves 1. */
	shape_make(&shape, 1600, 1000, 0U, 0U, KWL_STATUS_SIDE, 1U, 202, 203);
	kwl_status_place(&frame, &shape);
	check_int(frame.limits[0], 0, "limit of a pane that just fits");
	check_int(frame.limits[1], 1, "limit of a pane one too tall");
}

/*
 * The seen part of a pane: the card stands, its contents scroll under it.
 */
static void
case_area(void)
{
	struct kwl_status_shape shape;
	struct kwl_status_frame frame;
	struct kwl_status_area area;
	int32_t scroll[2] = { 30, 10 };

	shape_make(&shape, 1600, 1000, 0U, 0U, KWL_STATUS_SIDE, 1U, 300, 180);
	kwl_status_place(&frame, &shape);

	/* Left: 1008 + 6, 116 + 6 - 30; seen 122 for 214 - 12 = 202. */
	kwl_status_area_of(&frame, scroll, 0U, &area);
	check_area(&area, 1014, 92, 224, 122, 202, "left area");
	kwl_status_area_of(&frame, scroll, 1U, &area);
	check_area(&area, 1262, 112, 308, 122, 202, "right area");

	/* Without cards the area is the pane itself. */
	shape_make(&shape, 1600, 1000, 0U, 0U, KWL_STATUS_SIDE, 0U, 300, 180);
	kwl_status_place(&frame, &shape);
	kwl_status_area_of(&frame, scroll, 0U, &area);
	check_area(&area, 1008, 86, 236, 116, 214, "area without a card");
}

/*
 * Of a stacked page both cards move with the first scroll, and what is seen
 * of each is what of it is in the view.
 */
static void
case_area_stacked(void)
{
	struct kwl_status_shape shape;
	struct kwl_status_frame frame;
	struct kwl_status_area area;
	int32_t scroll[2] = { 0, 99 };

	/* View 116 to 336; cards 116 to 428 and 440 to 632. */
	shape_make(&shape, 400, 360, 0U, 0U, KWL_STATUS_SIDE, 1U, 300, 180);
	kwl_status_place(&frame, &shape);

	kwl_status_area_of(&frame, scroll, 0U, &area);
	check_area(&area, 30, 122, 340, 122, 214, "first at the top");
	kwl_status_area_of(&frame, scroll, 1U, &area);
	check_area(&area, 30, 446, 340, 446, 0, "second below the view");

	/* Scrolled 200: first seen 116 to 222, second 246 to 336. */
	scroll[0] = 200;
	kwl_status_area_of(&frame, scroll, 0U, &area);
	check_area(&area, 30, -78, 340, 116, 106, "first scrolled");
	kwl_status_area_of(&frame, scroll, 1U, &area);
	check_area(&area, 30, 246, 340, 246, 90, "second scrolled");

	/* Scrolled to the end: first 116 to 126, second 150 to 330. */
	scroll[0] = 296;
	kwl_status_area_of(&frame, scroll, 0U, &area);
	check_area(&area, 30, -174, 340, 116, 10, "first at the end");
	kwl_status_area_of(&frame, scroll, 1U, &area);
	check_area(&area, 30, 150, 340, 150, 180, "second at the end");

	/* Past it nothing of the first is seen. */
	scroll[0] = 400;
	kwl_status_area_of(&frame, scroll, 0U, &area);
	check_int(area.height, 0, "first gone");
}

/*
 * Keeping a scroll within 0 and its limit, and the nearest one that shows a
 * place.
 */
static void
case_scroll(void)
{
	check_int(kwl_status_scroll_clamp(-1, 100), 0, "clamp below");
	check_int(kwl_status_scroll_clamp(0, 100), 0, "clamp at 0");
	check_int(kwl_status_scroll_clamp(50, 100), 50, "clamp inside");
	check_int(kwl_status_scroll_clamp(100, 100), 100, "clamp at the limit");
	check_int(kwl_status_scroll_clamp(101, 100), 100, "clamp above");
	check_int(kwl_status_scroll_clamp(5, 0), 0, "clamp with limit 0");
	check_int(kwl_status_scroll_clamp(5, -1), 0, "clamp with a negative limit");

	/* A window of 100 at 50 shows 50 to 150. */
	check_int(kwl_status_scroll_reveal(50, 300, 100, 60, 36), 50, "reveal a seen place");
	check_int(kwl_status_scroll_reveal(50, 300, 100, 50, 36), 50, "reveal at the top edge");
	check_int(kwl_status_scroll_reveal(50, 300, 100, 49, 36), 49, "reveal one above");
	check_int(kwl_status_scroll_reveal(50, 300, 100, 114, 36), 50, "reveal at the bottom edge");
	check_int(kwl_status_scroll_reveal(50, 300, 100, 115, 36), 51, "reveal one below");
	check_int(kwl_status_scroll_reveal(50, 300, 100, 0, 36), 0, "reveal far above");
	check_int(kwl_status_scroll_reveal(50, 300, 100, 200, 36), 136, "reveal far below");
	check_int(kwl_status_scroll_reveal(50, 300, 100, 390, 36), 300, "reveal past the limit");
	check_int(kwl_status_scroll_reveal(50, 300, 100, 80, 100), 80, "reveal a place as tall as the window");
	check_int(kwl_status_scroll_reveal(50, 300, 100, 80, 150), 80, "reveal a taller place by its top");
	check_int(kwl_status_scroll_reveal(120, 300, 100, 80, 150), 80, "reveal a taller place from below");
	check_int(kwl_status_scroll_reveal(50, 0, 100, 200, 36), 0, "reveal with limit 0");
}

/*
 * The tiles: up to four across from 448 up, else two; 106 high with 10
 * between.
 */
static void
case_tiles(void)
{
	struct kwl_status_rect rect;

	check_int(kwl_status_tiles_across(448, 4U), 4, "four across at 448");
	check_int(kwl_status_tiles_across(447, 4U), 2, "two across at 447");
	check_int(kwl_status_tiles_across(448, 2U), 2, "two tiles");
	check_int(kwl_status_tiles_across(568, 3U), 3, "three tiles");
	check_int(kwl_status_tiles_across(568, 5U), 4, "five tiles");
	check_int(kwl_status_tiles_across(568, 1U), 1, "one tile");
	check_int(kwl_status_tiles_across(447, 1U), 1, "one tile, narrow");
	check_int(kwl_status_tiles_across(568, 0U), 0, "no tile");
	check_int(kwl_status_tiles_across(447, 0U), 0, "no tile, narrow");

	check_int(kwl_status_tiles_height(568, 4U), 106, "one row");
	check_int(kwl_status_tiles_height(568, 5U), 222, "two rows");
	check_int(kwl_status_tiles_height(568, 8U), 222, "two full rows");
	check_int(kwl_status_tiles_height(568, 9U), 338, "three rows");
	check_int(kwl_status_tiles_height(447, 2U), 106, "one narrow row");
	check_int(kwl_status_tiles_height(447, 3U), 222, "two narrow rows");
	check_int(kwl_status_tiles_height(568, 0U), 0, "no row");

	/* Four across 568: (568 - 30) / 4 = 134, the last takes 568 - 432 = 136. */
	kwl_status_tile_place(568, 4U, 0U, &rect);
	check_rect(&rect, 0, 0, 134, 106, "first of four");
	kwl_status_tile_place(568, 4U, 2U, &rect);
	check_rect(&rect, 288, 0, 134, 106, "third of four");
	kwl_status_tile_place(568, 4U, 3U, &rect);
	check_rect(&rect, 432, 0, 136, 106, "last of four");
	kwl_status_tile_place(568, 5U, 4U, &rect);
	check_rect(&rect, 0, 116, 134, 106, "fifth of five");

	/* Two across 447: (447 - 10) / 2 = 218, the right one 447 - 228 = 219. */
	kwl_status_tile_place(447, 3U, 0U, &rect);
	check_rect(&rect, 0, 0, 218, 106, "narrow first");
	kwl_status_tile_place(447, 3U, 1U, &rect);
	check_rect(&rect, 228, 0, 219, 106, "narrow second");
	kwl_status_tile_place(447, 3U, 2U, &rect);
	check_rect(&rect, 0, 116, 218, 106, "narrow third");

	kwl_status_tile_place(568, 1U, 0U, &rect);
	check_rect(&rect, 0, 0, 568, 106, "one alone");
	kwl_status_tile_place(447, 3U, 3U, &rect);
	check_rect(&rect, 0, 0, 0, 0, "past the last tile");
	kwl_status_tile_place(568, 0U, 0U, &rect);
	check_rect(&rect, 0, 0, 0, 0, "no tile to place");
}

/*
 * A slider: the knob's middle goes from 14 in to 14 short of the end.
 */
static void
case_slider(void)
{
	struct kwl_status_rect track = { 100, 10, 228, 28 };

	/* The middle runs 114 to 314, 2 a step. */
	check_int(kwl_status_slider_value(&track, 100), 0, "before the track's run");
	check_int(kwl_status_slider_value(&track, 113), 0, "one before the start");
	check_int(kwl_status_slider_value(&track, 114), 0, "the start");
	check_int(kwl_status_slider_value(&track, 116), 1, "one step in");
	check_int(kwl_status_slider_value(&track, 214), 50, "the middle");
	check_int(kwl_status_slider_value(&track, 313), 99, "one before the end");
	check_int(kwl_status_slider_value(&track, 314), 100, "the end");
	check_int(kwl_status_slider_value(&track, 400), 100, "past the end");

	/* The knob's left: 100 + 200 * value / 100. */
	check_int(kwl_status_slider_knob(&track, 0U), 100, "knob at 0");
	check_int(kwl_status_slider_knob(&track, 33U), 166, "knob at 33");
	check_int(kwl_status_slider_knob(&track, 50U), 200, "knob at 50");
	check_int(kwl_status_slider_knob(&track, 100U), 300, "knob at 100");
	check_int(kwl_status_slider_knob(&track, 101U), 300, "knob past 100");

	/* A track no wider than its knob has no run. */
	track.width = 29;
	check_int(kwl_status_slider_value(&track, 114), 0, "29 wide, start");
	check_int(kwl_status_slider_value(&track, 115), 100, "29 wide, end");
	track.width = 28;
	check_int(kwl_status_slider_value(&track, 200), 0, "28 wide");
	track.width = 20;
	check_int(kwl_status_slider_value(&track, 200), 0, "20 wide");
}

/*
 * What a moved press is, and the step a swipe takes.
 */
static void
case_drag(void)
{
	check_int(kwl_status_drag_kind(0, 0), KWL_STATUS_DRAG_PRESS, "still");
	check_int(kwl_status_drag_kind(9, 9), KWL_STATUS_DRAG_PRESS, "9 both ways");
	check_int(kwl_status_drag_kind(-9, -9), KWL_STATUS_DRAG_PRESS, "9 back");
	check_int(kwl_status_drag_kind(10, 0), KWL_STATUS_DRAG_SWIPE, "10 right");
	check_int(kwl_status_drag_kind(-10, 0), KWL_STATUS_DRAG_SWIPE, "10 left");
	check_int(kwl_status_drag_kind(0, 10), KWL_STATUS_DRAG_SCROLL, "10 down");
	check_int(kwl_status_drag_kind(0, -10), KWL_STATUS_DRAG_SCROLL, "10 up");
	check_int(kwl_status_drag_kind(10, 10), KWL_STATUS_DRAG_SCROLL, "even goes to scroll");
	check_int(kwl_status_drag_kind(11, 10), KWL_STATUS_DRAG_SWIPE, "a little more sideways");
	check_int(kwl_status_drag_kind(9, 10), KWL_STATUS_DRAG_SCROLL, "a little more down");
	check_int(kwl_status_drag_kind(-30, 29), KWL_STATUS_DRAG_SWIPE, "slant left");
	check_int(kwl_status_drag_kind(29, -30), KWL_STATUS_DRAG_SCROLL, "slant up");

	check_int(kwl_status_swipe_step(0), 0, "no swipe");
	check_int(kwl_status_swipe_step(-59), 0, "59 left");
	check_int(kwl_status_swipe_step(-60), 1, "60 left is next");
	check_int(kwl_status_swipe_step(-500), 1, "far left");
	check_int(kwl_status_swipe_step(59), 0, "59 right");
	check_int(kwl_status_swipe_step(60), -1, "60 right is back");
	check_int(kwl_status_swipe_step(500), -1, "far right");
}

/*
 * A touch pad: 60 * 256 sideways is one step, once a gesture; 200 ms of
 * rest starts the next.
 */
static void
case_pad(void)
{
	struct kwl_status_pad pad;

	memset(&pad, 0, sizeof(pad));
	check_int(kwl_status_pad_step(&pad, 15359, 1000U), 0, "one short of a step");
	check_int(kwl_status_pad_step(&pad, 1, 1010U), 1, "the step");
	check_int(kwl_status_pad_step(&pad, 15360, 1020U), 0, "spent");
	check_int(kwl_status_pad_step(&pad, 15360, 1219U), 0, "199 ms later, still spent");
	check_int(kwl_status_pad_step(&pad, -15360, 1419U), -1, "200 ms later, a new gesture back");

	/* What was gathered is dropped after the rest, and kept within it. */
	memset(&pad, 0, sizeof(pad));
	check_int(kwl_status_pad_step(&pad, 10000, 1000U), 0, "gathering");
	check_int(kwl_status_pad_step(&pad, 10000, 1200U), 0, "rest drops it");
	check_int(kwl_status_pad_step(&pad, 5359, 1201U), 0, "one short again");
	check_int(kwl_status_pad_step(&pad, 1, 1202U), 1, "then the step");
	memset(&pad, 0, sizeof(pad));
	check_int(kwl_status_pad_step(&pad, 10000, 1000U), 0, "gathering again");
	check_int(kwl_status_pad_step(&pad, 10000, 1199U), 1, "199 ms keeps it");

	/* Going back and forth cancels. */
	memset(&pad, 0, sizeof(pad));
	check_int(kwl_status_pad_step(&pad, 10000, 1000U), 0, "one way");
	check_int(kwl_status_pad_step(&pad, -10000, 1001U), 0, "and back");
	check_int(kwl_status_pad_step(&pad, 15359, 1002U), 0, "from nothing, one short");
	check_int(kwl_status_pad_step(&pad, 1, 1003U), 1, "from nothing, the step");

	/* The largest moves stay within the number. */
	memset(&pad, 0, sizeof(pad));
	check_int(kwl_status_pad_step(&pad, 100, 1000U), 0, "a little");
	check_int(kwl_status_pad_step(&pad, INT32_MAX, 1001U), 1, "the largest forward");
	memset(&pad, 0, sizeof(pad));
	check_int(kwl_status_pad_step(&pad, -100, 1000U), 0, "a little back");
	check_int(kwl_status_pad_step(&pad, INT32_MIN, 1001U), -1, "the largest back");
}

/*
 * The focus goes round: 0 is none, 1 to count are the places.
 */
static void
case_focus(void)
{
	check_int(kwl_status_focus_step(0U, 0U, 0U), 0, "nothing to focus");
	check_int(kwl_status_focus_step(0U, 3U, 1U), 0, "nothing left to focus");
	check_int(kwl_status_focus_step(5U, 0U, 0U), 1, "first from none");
	check_int(kwl_status_focus_step(5U, 0U, 1U), 5, "last from none");
	check_int(kwl_status_focus_step(5U, 1U, 0U), 2, "on");
	check_int(kwl_status_focus_step(5U, 4U, 0U), 5, "to the last");
	check_int(kwl_status_focus_step(5U, 5U, 0U), 1, "round to the first");
	check_int(kwl_status_focus_step(5U, 5U, 1U), 4, "back");
	check_int(kwl_status_focus_step(5U, 1U, 1U), 5, "back round to the last");
	check_int(kwl_status_focus_step(5U, 6U, 0U), 1, "a gone place, forward");
	check_int(kwl_status_focus_step(5U, 6U, 1U), 5, "a gone place, back");
	check_int(kwl_status_focus_step(1U, 1U, 0U), 1, "one place, on");
	check_int(kwl_status_focus_step(1U, 1U, 1U), 1, "one place, back");
}
