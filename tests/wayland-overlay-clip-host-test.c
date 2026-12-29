/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the video plane's rules on rectangles
 * (userland/desktop/wayland/overlay-state.c): the cut of a video's place at
 * the output's edges (an 854x480 picture shown at 820x461 moved out of each
 * side a pixel at a time, and random boxes), whether what lies over a video
 * of a lower window lets it show, and whether a window and its videos cover
 * a rectangle.
 */

#include "userland/desktop/wayland/overlay-state.c"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define SCREEN_WIDTH	1920
#define SCREEN_HEIGHT	1080

static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static struct kwl_overlay_box box(int32_t x, int32_t y, uint32_t width, uint32_t height);
static int same(const struct kwl_overlay_box *a, const struct kwl_overlay_box *b);
static int edge_moves_little(double from, double cut, double taken, double shown);
static int try_clip(int32_t x, int32_t y, unsigned *passed);
static void case_clip_edges(void);
static void case_clip_points(void);
static uint32_t random_next(uint32_t limit);
static void case_clip_random(void);
static void case_covers(void);
static void case_covered(void);

int
main(
	void)
{
	case_clip_edges();
	case_clip_points();
	case_clip_random();
	case_covers();
	case_covered();

	printf("wayland-overlay-clip-host-test: %u checks, %u failures\n", checks, failures);
	printf("wayland-overlay-clip-host-test: %s\n", failures == 0U ? "PASS" : "FAIL");
	return failures == 0U ? 0 : 1;
}

static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (condition)
		return;
	failures++;
	if (failures <= 20U)
		printf("FAIL %s\n", name);
}

static struct kwl_overlay_box
box(
	int32_t x,
	int32_t y,
	uint32_t width,
	uint32_t height)
{
	struct kwl_overlay_box made;

	made.x = x;
	made.y = y;
	made.width = width;
	made.height = height;
	return made;
}

static int
same(
	const struct kwl_overlay_box *a,
	const struct kwl_overlay_box *b)
{
	return a->x == b->x && a->y == b->y && a->width == b->width && a->height == b->height;
}

/* Whether the picture's edge at cut pixels into a place of shown moves at most half a pixel when taken on an even one. */
static int
edge_moves_little(
	double from,
	double cut,
	double taken,
	double shown)
{
	double ideal;
	double even;

	ideal = from + cut * taken / shown;
	even = 2.0 * floor(ideal / 2.0 + 0.5);
	return fabs(even - ideal) * shown / taken <= 0.5 + 1e-9;
}

/* The request's video with its place at x, y: what the cut must give is worked out here from the rule. */
static int
try_clip(
	int32_t x,
	int32_t y,
	unsigned *passed)
{
	struct kwl_overlay_box source;
	struct kwl_overlay_box destination;
	int64_t left;
	int64_t top;
	int64_t right;
	int64_t bottom;
	int expected;
	int clipped;

	source = box(0, 0, 854U, 480U);
	destination = box(x, y, 820U, 461U);
	left = x < 0 ? 0 : x;
	top = y < 0 ? 0 : y;
	right = x + 820 > SCREEN_WIDTH ? SCREEN_WIDTH : x + 820;
	bottom = y + 461 > SCREEN_HEIGHT ? SCREEN_HEIGHT : y + 461;
	expected = edge_moves_little(0.0, (double)(left - x), 854.0, 820.0) &&
	    edge_moves_little(0.0, (double)(right - x), 854.0, 820.0) &&
	    edge_moves_little(0.0, (double)(top - y), 480.0, 461.0) &&
	    edge_moves_little(0.0, (double)(bottom - y), 480.0, 461.0);

	clipped = kwl_overlay_clip(&source, &destination, SCREEN_WIDTH, SCREEN_HEIGHT);
	check(clipped == expected, "cut taken exactly when no edge moves over half a pixel");
	if (!clipped) {
		check(source.x == 0 && source.y == 0 && source.width == 854U && source.height == 480U &&
		    destination.x == x && destination.y == y && destination.width == 820U && destination.height == 461U,
		    "a refused cut changes nothing");
		return 0;
	}
	(*passed)++;
	check(destination.x == left && destination.y == top &&
	    (int64_t)destination.width == right - left && (int64_t)destination.height == bottom - top,
	    "the place is the part on the output");
	check(((uint32_t)source.x | (uint32_t)source.y | source.width | source.height) % 2U == 0U, "the picture's part is even");
	check(source.x >= 0 && source.y >= 0 && (uint32_t)source.x + source.width <= 854U &&
	    (uint32_t)source.y + source.height <= 480U, "the picture's part is in the picture");
	return 1;
}

static void
case_clip_edges(void)
{
	unsigned passed[4];
	int32_t step;

	passed[0] = 0U;
	passed[1] = 0U;
	passed[2] = 0U;
	passed[3] = 0U;
	for (step = 0; step < 820; step++)
		(void)try_clip(-step, 200, &passed[0]);
	for (step = 0; step < 820; step++)
		(void)try_clip(SCREEN_WIDTH - 820 + step, 200, &passed[1]);
	for (step = 0; step < 461; step++)
		(void)try_clip(300, -step, &passed[2]);
	for (step = 0; step < 461; step++)
		(void)try_clip(300, SCREEN_HEIGHT - 461 + step, &passed[3]);
	check(passed[0] > 100U && passed[1] > 100U && passed[2] > 50U && passed[3] > 50U, "many places take the plane");
	printf("cut at left %u/820, right %u/820, top %u/461, bottom %u/461\n", passed[0], passed[1], passed[2], passed[3]);
}

/* Single places, their values worked out by hand. */
static void
case_clip_points(void)
{
	struct kwl_overlay_box source;
	struct kwl_overlay_box destination;

	/* Inside the output nothing changes. */
	source = box(0, 0, 854U, 480U);
	destination = box(100, 100, 820U, 461U);
	check(kwl_overlay_clip(&source, &destination, 1920U, 1080U) == 1 && source.width == 854U && destination.width == 820U, "inside the output");

	/* One pixel out on the left is 1.04 of the picture: the even 2 is 0.92 of a pixel away. */
	source = box(0, 0, 854U, 480U);
	destination = box(-1, 100, 820U, 461U);
	check(kwl_overlay_clip(&source, &destination, 1920U, 1080U) == 0 && destination.x == -1, "one pixel out");

	/* Two pixels out is 2.08 of the picture: the even 2 is 0.08 of a pixel away. */
	source = box(0, 0, 854U, 480U);
	destination = box(-2, 100, 820U, 461U);
	check(kwl_overlay_clip(&source, &destination, 1920U, 1080U) == 1 && source.x == 2 && source.width == 852U &&
	    destination.x == 0 && destination.width == 818U, "two pixels out");

	/* At ten times a pixel of the picture is ten of the output. */
	source = box(0, 0, 100U, 100U);
	destination = box(-3, 0, 1000U, 1000U);
	check(kwl_overlay_clip(&source, &destination, 1920U, 1080U) == 0, "ten times, three out");
	destination = box(-20, 0, 1000U, 1000U);
	check(kwl_overlay_clip(&source, &destination, 1920U, 1080U) == 1 && source.x == 2 && source.width == 98U &&
	    destination.width == 980U, "ten times, twenty out");

	/* Wholly off the output. */
	source = box(0, 0, 100U, 100U);
	destination = box(1920, 0, 100U, 100U);
	check(kwl_overlay_clip(&source, &destination, 1920U, 1080U) == 0, "off the output");
}

static uint32_t
random_next(
	uint32_t limit)
{
	static uint64_t state = 0x9e3779b97f4a7c15ULL;

	state ^= state << 13;
	state ^= state >> 7;
	state ^= state << 17;
	return (uint32_t)(state % limit);
}

/* Random pictures and places: whatever is taken stays within both and moves by at most half a pixel. */
static void
case_clip_random(void)
{
	struct kwl_overlay_box source;
	struct kwl_overlay_box destination;
	struct kwl_overlay_box old_source;
	struct kwl_overlay_box old_destination;
	uint32_t buffer_width;
	uint32_t buffer_height;
	uint32_t screen_width;
	uint32_t screen_height;
	unsigned index;
	unsigned taken;
	double scale;
	double edge;
	int clipped;

	taken = 0U;
	for (index = 0U; index < 100000U; index++) {
		buffer_width = 2U + random_next(4096U);
		buffer_height = 2U + random_next(4096U);
		source.x = (int32_t)(random_next(buffer_width) & ~1U);
		source.y = (int32_t)(random_next(buffer_height) & ~1U);
		source.width = (1U + random_next(buffer_width - (uint32_t)source.x)) & ~1U;
		source.height = (1U + random_next(buffer_height - (uint32_t)source.y)) & ~1U;
		if (index % 17U == 0U)
			source.width |= 1U;
		destination.x = (int32_t)random_next(8000U) - 3000;
		destination.y = (int32_t)random_next(8000U) - 3000;
		destination.width = random_next(4000U);
		destination.height = random_next(4000U);
		screen_width = 1U + random_next(4000U);
		screen_height = 1U + random_next(4000U);
		old_source = source;
		old_destination = destination;

		clipped = kwl_overlay_clip(&source, &destination, screen_width, screen_height);
		if (!clipped) {
			check(same(&source, &old_source) && same(&destination, &old_destination), "random: refused changes nothing");
			continue;
		}
		taken++;
		check(((uint32_t)source.x | (uint32_t)source.y | source.width | source.height) % 2U == 0U, "random: even");
		check(source.width >= 2U && source.height >= 2U && source.x >= old_source.x && source.y >= old_source.y &&
		    (uint32_t)source.x + source.width <= (uint32_t)old_source.x + old_source.width &&
		    (uint32_t)source.y + source.height <= (uint32_t)old_source.y + old_source.height, "random: within the picture");
		check(destination.x >= 0 && destination.y >= 0 && (uint32_t)destination.x + destination.width <= screen_width &&
		    (uint32_t)destination.y + destination.height <= screen_height, "random: on the output");

		/* Each edge of the picture taken, carried back to the output by the old scale, is within half a pixel. */
		scale = (double)old_destination.width / (double)old_source.width;
		edge = old_destination.x + (source.x - old_source.x) * scale;
		check(fabs(edge - destination.x) <= 0.5 + 1e-6, "random: left edge");
		edge = old_destination.x + (source.x + (double)source.width - old_source.x) * scale;
		check(fabs(edge - (destination.x + (double)destination.width)) <= 0.5 + 1e-6, "random: right edge");
		scale = (double)old_destination.height / (double)old_source.height;
		edge = old_destination.y + (source.y - old_source.y) * scale;
		check(fabs(edge - destination.y) <= 0.5 + 1e-6, "random: top edge");
		edge = old_destination.y + (source.y + (double)source.height - old_source.y) * scale;
		check(fabs(edge - (destination.y + (double)destination.height)) <= 0.5 + 1e-6, "random: bottom edge");
	}
	check(taken > 100U, "random: some taken");
	printf("random: %u of 100000 taken\n", taken);
}

/* What lies over a video of a lower window: the windows of a table, over a video at 100,100 400x300. */
static void
case_covers(void)
{
	struct kwl_overlay_box video;
	struct kwl_overlay_cover cover;
	struct kwl_overlay_cover pair[2];

	video = box(100, 100, 400U, 300U);
	check(kwl_overlay_covers_clear(&video, 1U, NULL, 0U) == 1, "nothing over a video below");
	check(kwl_overlay_covers_clear(&video, 0U, NULL, 0U) == 0, "a video above the desktop of a lower window");

	/* An opaque window over part of it. */
	memset(&cover, 0, sizeof(cover));
	cover.box = box(300, 200, 500U, 500U);
	cover.opaque = cover.box;
	check(kwl_overlay_covers_clear(&video, 1U, &cover, 1U) == 1, "opaque window over it");
	check(kwl_overlay_covers_clear(&video, 0U, &cover, 1U) == 0, "opaque window over a video above the desktop");

	/* See-through: no opaque part, or one that does not hold the overlap. */
	cover.opaque = box(0, 0, 0U, 0U);
	check(kwl_overlay_covers_clear(&video, 1U, &cover, 1U) == 0, "a window with no opaque part");
	cover.opaque = box(320, 200, 480U, 500U);
	check(kwl_overlay_covers_clear(&video, 1U, &cover, 1U) == 0, "an opaque part short of the overlap");
	cover.opaque = box(300, 200, 200U, 200U);
	check(kwl_overlay_covers_clear(&video, 1U, &cover, 1U) == 1, "an opaque part holding the overlap");
	cover.opaque = cover.box;
	cover.translucent = 1U;
	check(kwl_overlay_covers_clear(&video, 1U, &cover, 1U) == 0, "a see-through window");
	cover.translucent = 0U;

	cover.glass = 1U;
	check(kwl_overlay_covers_clear(&video, 1U, &cover, 1U) == 0, "glass over it");
	cover.glass = 0U;
	cover.moving = 1U;
	check(kwl_overlay_covers_clear(&video, 1U, &cover, 1U) == 0, "a moving window");
	cover.moving = 0U;

	/* A blur reads as far as it reaches. */
	cover.box = box(520, 100, 100U, 100U);
	cover.opaque = cover.box;
	cover.blur = 1U;
	cover.reach = 30U;
	check(kwl_overlay_covers_clear(&video, 1U, &cover, 1U) == 0, "a blur that reaches it");
	cover.reach = 10U;
	check(kwl_overlay_covers_clear(&video, 1U, &cover, 1U) == 1, "a blur that does not reach it");
	cover.blur = 0U;

	/* A window centred over the darkened scene covers all of it, wherever its own box is. */
	cover.centred = 1U;
	check(kwl_overlay_covers_clear(&video, 1U, &cover, 1U) == 0, "a centred window");
	cover.centred = 0U;

	/* A window beside it is nothing to it, whatever it is. */
	cover.box = box(500, 100, 100U, 100U);
	cover.glass = 1U;
	cover.translucent = 1U;
	cover.opaque = box(0, 0, 0U, 0U);
	check(kwl_overlay_covers_clear(&video, 1U, &cover, 1U) == 1, "a window beside it");

	/* One bad window among good ones. */
	memset(pair, 0, sizeof(pair));
	pair[0].box = box(100, 100, 50U, 50U);
	pair[0].opaque = pair[0].box;
	pair[1].box = box(400, 300, 50U, 50U);
	pair[1].glass = 1U;
	check(kwl_overlay_covers_clear(&video, 1U, pair, 2U) == 0, "one of two with glass");
	pair[1].glass = 0U;
	pair[1].opaque = pair[1].box;
	check(kwl_overlay_covers_clear(&video, 1U, pair, 2U) == 1, "two opaque");
}

/* Whether a window and its videos cover its place on a 1920x1080 screen. */
static void
case_covered(void)
{
	struct kwl_overlay_box area;
	struct kwl_overlay_box parts[KWL_OVERLAY_COVERED_PARTS + 1U];

	area = box(0, 0, 1920U, 1080U);
	check(kwl_overlay_covered(&area, NULL, 0U) == 0, "nothing covers");
	parts[0] = area;
	check(kwl_overlay_covered(&area, parts, 1U) == 1, "one part, all of it");
	parts[0] = box(-10, -10, 2000U, 1100U);
	check(kwl_overlay_covered(&area, parts, 1U) == 1, "one part past it");

	/* A video with bars above and below, one bar opaque or both. */
	parts[0] = box(0, 140, 1920U, 800U);
	parts[1] = box(0, 0, 1920U, 140U);
	parts[2] = box(0, 940, 1920U, 140U);
	check(kwl_overlay_covered(&area, parts, 1U) == 0, "a letterboxed video alone");
	check(kwl_overlay_covered(&area, parts, 2U) == 0, "with one bar");
	check(kwl_overlay_covered(&area, parts, 3U) == 1, "with both bars");
	parts[2] = box(1, 940, 1919U, 140U);
	check(kwl_overlay_covered(&area, parts, 3U) == 0, "a pixel short");

	/* Two parts that overlap, and a hole where four meet. */
	parts[0] = box(0, 0, 1000U, 1080U);
	parts[1] = box(900, 0, 1020U, 1080U);
	check(kwl_overlay_covered(&area, parts, 2U) == 1, "two overlapping");
	parts[0] = box(0, 0, 960U, 540U);
	parts[1] = box(960, 0, 960U, 540U);
	parts[2] = box(0, 540, 960U, 540U);
	parts[3] = box(961, 540, 959U, 540U);
	check(kwl_overlay_covered(&area, parts, 4U) == 0, "a column left open");

	parts[0] = box(0, 0, 0U, 0U);
	check(kwl_overlay_covered(&area, parts, 1U) == 0, "an empty part");
	area = box(0, 0, 0U, 0U);
	check(kwl_overlay_covered(&area, parts, 1U) == 0, "an empty area");
}
