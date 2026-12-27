/*
 * Copyright (C) 2026 Awe Morris
 * SPDX-License-Identifier: Zlib
 */

/*
 * A large gradient is kept as a color ramp and the geometry it is read by, so
 * two of them can have the very same texels and still draw otherwise: a conic
 * one turned by another from angle, or one about another center.  This test
 * checks that the lists of two scenes holding such ramps are told apart (the
 * view then draws the second), and that two of one gradient are not.
 * tests/browser-gradient-ramp-host-test.sh builds it over the browser's
 * objects.
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "base/base.h"
#include "css/css.h"
#include "image/image.h"
#include "paint/paint.h"

/* The box the gradients are painted over. */
#define BOX_WIDTH	400
#define BOX_HEIGHT	2000

/* A conic gradient from red to blue, turned by angle, about a point so many percent along the box's width. */
static void
make_conic(
	struct css_gradient *gradient,
	float angle,
	float across)
{
	memset(gradient, 0, sizeof(*gradient));
	gradient->kind = CSS_GRADIENT_CONIC;
	gradient->angle = angle;
	gradient->at[0].percent = across;
	gradient->at[1].percent = 50.0f;
	gradient->count = 2;
	gradient->stops[0].color = 0xffff0000u;
	gradient->stops[0].position = 0.0f;
	gradient->stops[0].unit = CSS_GRADIENT_AT_DEGREES;
	gradient->stops[1].color = 0xff0000ffu;
	gradient->stops[1].position = 360.0f;
	gradient->stops[1].unit = CSS_GRADIENT_AT_DEGREES;
}

/* The first thing an image item of the one gradient differs in from one of the other (NULL: nothing). */
static const char *
compare(
	struct wb_arena *arena,
	const struct css_gradient *first,
	const struct css_gradient *second,
	const char *what,
	int *failures)
{
	struct img_bitmap bitmaps[2];
	struct paint_item items[2];
	int index;

	/* Both ramps, over one box. */
	memset(bitmaps, 0, sizeof(bitmaps));
	if (paint_gradient_ramp_render(arena, first, BOX_WIDTH, BOX_HEIGHT, &bitmaps[0]) != 0 ||
	    paint_gradient_ramp_render(arena, second, BOX_WIDTH, BOX_HEIGHT, &bitmaps[1]) != 0) {
		printf("%s: no ramp\n", what);
		(*failures)++;
		return NULL;
	}

	/* The texels are one: only the geometry tells the two apart. */
	if (bitmaps[0].width != bitmaps[1].width || bitmaps[0].height != bitmaps[1].height ||
	    memcmp(bitmaps[0].pixels, bitmaps[1].pixels, (size_t)bitmaps[0].width * (size_t)bitmaps[0].height * sizeof(uint32_t)) != 0) {
		printf("%s: the ramps differ, so the test tells nothing\n", what);
		(*failures)++;
	}

	/* The same items but for their pictures. */
	memset(items, 0, sizeof(items));
	for (index = 0; index < 2; index++) {
		items[index].kind = PAINT_IMAGE;
		items[index].width = BOX_WIDTH * 64;
		items[index].height = BOX_HEIGHT * 64;
		items[index].image = &bitmaps[index];
	}
	return paint_items_differ(&items[0], &items[1], 0);
}

int
main(void)
{
	struct css_gradient plain;
	struct css_gradient turned;
	struct css_gradient moved;
	struct wb_arena arena;
	const char *difference;
	int failures;

	wb_arena_init(&arena, 65536);
	failures = 0;
	make_conic(&plain, 0.0f, 50.0f);
	make_conic(&turned, 90.0f, 50.0f);
	make_conic(&moved, 0.0f, 25.0f);

	/* One gradient twice draws the same. */
	difference = compare(&arena, &plain, &plain, "same", &failures);
	if (difference != NULL) {
		printf("same: told apart by %s\n", difference);
		failures++;
	}

	/* Another from angle, another center. */
	difference = compare(&arena, &plain, &turned, "from", &failures);
	if (difference == NULL) {
		printf("from: not told apart\n");
		failures++;
	}
	difference = compare(&arena, &plain, &moved, "center", &failures);
	if (difference == NULL) {
		printf("center: not told apart\n");
		failures++;
	}

	wb_arena_release(&arena);
	printf("scenes of ramps: %s\n", failures == 0 ? "told apart" : "FAILED");
	return failures == 0 ? 0 : 1;
}
