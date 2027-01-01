/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the soft masks of libpdf's display list: fills, images and
 * patterns drawn through a mask, the level beyond a mask's pixels, the
 * interpolation between them, a mask with a parent and the most masks a
 * list may hold.
 *
 * Every list draws on a white target of 16 by 8 pixels at one pixel a point
 * and every expected value is read on row 4, whose pixels' centres are at
 * (x + 0.5, 4.5).  A level m of a mask over an opaque colour gives the alpha
 * m (of 255), so black over white leaves the gray 255 - m.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pdf.h>

#include "internal.h"

/* The target's size in pixels, and the row the cases read. */
#define TARGET_WIDTH 16
#define TARGET_HEIGHT 8
#define TARGET_ROW 4

/* The pixels the lists are drawn into, cleared to white before each drawing. */
static uint32_t target[TARGET_WIDTH * TARGET_HEIGHT];

/* How many checks have failed; the program fails when there is any. */
static int failures;

static void check(const char *name, int condition);
static struct pdf_display_builder *make_builder(void);
static unsigned char *make_levels(size_t width, size_t height, unsigned char left, unsigned char right);
static unsigned char *make_red_pixels(void);
static unsigned char add_mask(struct pdf_display_builder *builder, size_t width, size_t height, double density, unsigned char left, unsigned char right, unsigned char outside, unsigned char parent);
static void make_rectangle(unsigned char verbs[5], struct pdf_point points[4]);
static void make_style(struct pdf_display_item *style);
static void add_black(struct pdf_display_builder *builder);
static void draw(struct pdf_display_builder *builder);
static void check_pixel(const char *name, int x, uint32_t expected);
static void check_row(const char *name, uint32_t expected);
static void test_unmasked(void);
static void test_columns(void);
static void test_outside(void);
static void test_density(void);
static void test_interpolation(void);
static void test_parent(void);
static void test_empty(void);
static void test_image(void);
static void test_pattern(void);
static void test_limit(void);

/*
 * Runs every case and reports whether all of them passed.
 */
int
main(
	void)
{
	/* Draws each kind of mask. */
	test_unmasked();
	test_columns();
	test_outside();
	test_density();
	test_interpolation();
	test_parent();
	test_empty();
	test_image();
	test_pattern();
	test_limit();

	/* Fails the run when any check did. */
	if (failures != 0) {
		printf("libpdf-mask-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("libpdf-mask-host-test: PASS\n");
	return 0;
}

/* Counts and names a check that does not hold. */
static void
check(
	const char *name,
	int condition)
{
	/* A check that holds says nothing. */
	if (condition)
		return;

	/* Names what failed. */
	printf("FAIL: %s\n", name);
	failures++;
}

/* Makes an empty builder, ending the run without one. */
static struct pdf_display_builder *
make_builder(
	void)
{
	struct pdf_display_builder *builder;
	int error;

	/* Nothing can be tested without a list. */
	error = pdf_display_create(&builder);
	if (error != 0) {
		printf("libpdf-mask-host-test: FAIL (create)\n");
		exit(1);
	}

	/* Succeeded: the builder is empty. */
	return builder;
}

/* Makes a mask's levels: one level in the left half of the columns, another in the right. */
static unsigned char *
make_levels(
	size_t width,
	size_t height,
	unsigned char left,
	unsigned char right)
{
	unsigned char *levels;
	size_t x;
	size_t y;

	/* Allocates a byte for each pixel. */
	levels = malloc(width * height);
	if (levels == NULL) {
		printf("libpdf-mask-host-test: FAIL (levels)\n");
		exit(1);
	}

	/* Fills each half with its level. */
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			levels[y * width + x] = right;
			if (x < width / 2)
				levels[y * width + x] = left;
		}
	}

	/* Succeeded: the levels are the caller's. */
	return levels;
}

/* Makes an image's two opaque red pixels, RGBA. */
static unsigned char *
make_red_pixels(
	void)
{
	unsigned char *pixels;

	/* Allocates four bytes a pixel. */
	pixels = malloc(8);
	if (pixels == NULL) {
		printf("libpdf-mask-host-test: FAIL (pixels)\n");
		exit(1);
	}

	/* Red and opaque, twice. */
	memcpy(pixels, "\xff\x00\x00\xff\xff\x00\x00\xff", 8);

	/* Succeeded: the pixels are the caller's. */
	return pixels;
}

/* Adds a mask at the origin of halves of two levels and reports its number. */
static unsigned char
add_mask(
	struct pdf_display_builder *builder,
	size_t width,
	size_t height,
	double density,
	unsigned char left,
	unsigned char right,
	unsigned char outside,
	unsigned char parent)
{
	struct pdf_display_mask mask;
	unsigned char *levels;
	unsigned char number;
	int error;

	/* A mask without pixels has no levels. */
	levels = NULL;
	if (width != 0 && height != 0)
		levels = make_levels(width, height, left, right);

	/* Describes the mask. */
	memset(&mask, 0, sizeof(mask));
	mask.width = width;
	mask.height = height;
	mask.density = density;
	mask.outside = outside;
	mask.parent = parent;

	/* Hands it to the list, which takes the levels over. */
	number = 0;
	error = pdf_display_add_mask(builder, levels, &mask, &number);
	check("a mask is added", error == 0);

	/* Succeeded: the mask's number. */
	return number;
}

/* Makes the path of the whole target's rectangle. */
static void
make_rectangle(
	unsigned char verbs[5],
	struct pdf_point points[4])
{
	/* The rectangle's four sides. */
	verbs[0] = PDF_PATH_MOVE;
	verbs[1] = PDF_PATH_LINE;
	verbs[2] = PDF_PATH_LINE;
	verbs[3] = PDF_PATH_LINE;
	verbs[4] = PDF_PATH_CLOSE;

	/* Its corners, from the top left, clockwise. */
	points[0].x = 0.0;
	points[0].y = 0.0;
	points[1].x = (double)TARGET_WIDTH;
	points[1].y = 0.0;
	points[2].x = (double)TARGET_WIDTH;
	points[2].y = (double)TARGET_HEIGHT;
	points[3].x = 0.0;
	points[3].y = (double)TARGET_HEIGHT;
}

/* Makes an opaque black, Normal style filled by the nonzero rule. */
static void
make_style(
	struct pdf_display_item *style)
{
	/* The colour stays black: every field not set is zero. */
	memset(style, 0, sizeof(*style));
	style->rule = PDF_FILL_NONZERO;
	style->alpha = 1.0;
	style->blend = PDF_BLEND_NORMAL;
}

/* Appends a black fill of the whole target. */
static void
add_black(
	struct pdf_display_builder *builder)
{
	unsigned char verbs[5];
	struct pdf_point points[4];
	struct pdf_display_item style;
	int error;

	/* Describes the fill. */
	make_rectangle(verbs, points);
	make_style(&style);

	/* Appends it. */
	error = pdf_display_add_path(builder, PDF_ITEM_FILL, verbs, 5, points, 4, &style);
	check("a fill is added", error == 0);
}

/* Finishes a list, draws it on a white target and frees it. */
static void
draw(
	struct pdf_display_builder *builder)
{
	size_t index;
	int error;

	/* Clears the target to white. */
	for (index = 0; index < TARGET_WIDTH * TARGET_HEIGHT; index++)
		target[index] = 0xffffffffU;

	/* Draws the finished list at one pixel a point. */
	pdf_display_finish(builder);
	error = pdf_display_list_rasterize(&builder->list, target, TARGET_WIDTH, TARGET_WIDTH, TARGET_HEIGHT, 1.0, 0.0, 0.0);
	check("the list is drawn", error == 0);

	/* The list and the levels and pixels it owns are done with. */
	pdf_display_free(builder);
}

/* Checks one pixel of the row the cases read. */
static void
check_pixel(
	const char *name,
	int x,
	uint32_t expected)
{
	uint32_t pixel;

	/* Reports the pixel found beside the one expected. */
	pixel = target[TARGET_ROW * TARGET_WIDTH + x];
	if (pixel != expected)
		printf("  x=%d: %08x, expected %08x\n", x, (unsigned)pixel, (unsigned)expected);

	/* Counts the failure. */
	check(name, pixel == expected);
}

/* Checks every pixel of the row the cases read. */
static void
check_row(
	const char *name,
	uint32_t expected)
{
	int x;

	/* Each pixel across the row. */
	for (x = 0; x < TARGET_WIDTH; x++)
		check_pixel(name, x, expected);
}

/* A fill without a mask is drawn as it is. */
static void
test_unmasked(
	void)
{
	struct pdf_display_builder *builder;

	/* Fills without choosing a mask. */
	builder = make_builder();
	add_black(builder);
	draw(builder);

	/* All black. */
	check_row("without a mask", 0xff000000U);
}

/* A mask of 255 on the left and 0 on the right shows only the left. */
static void
test_columns(
	void)
{
	struct pdf_display_builder *builder;
	unsigned char number;

	/* Fills through a mask the size of the target. */
	builder = make_builder();
	number = add_mask(builder, 16, 8, 1.0, 255, 0, 0, 0);
	pdf_display_use_mask(builder, number);
	add_black(builder);
	draw(builder);

	/* Black on the left, the white left on the right. */
	check_pixel("the opaque half", 3, 0xff000000U);
	check_pixel("the clear half", 12, 0xffffffffU);
}

/* Beyond a mask's pixels, its outside level applies. */
static void
test_outside(
	void)
{
	struct pdf_display_builder *builder;
	unsigned char number;

	/* Fills through a mask of the left half only, 51 beyond it. */
	builder = make_builder();
	number = add_mask(builder, 8, 8, 1.0, 255, 255, 51, 0);
	pdf_display_use_mask(builder, number);
	add_black(builder);
	draw(builder);

	/* Black within the mask, and alpha 51 beyond it: 255 - 51 = 204. */
	check_pixel("within the mask", 3, 0xff000000U);
	check_pixel("beyond the mask", 12, 0xffccccccU);
}

/* A mask of two pixels a point is read at its density. */
static void
test_density(
	void)
{
	struct pdf_display_builder *builder;
	unsigned char number;

	/* Fills through a mask of 102 twice as fine as the target. */
	builder = make_builder();
	number = add_mask(builder, 32, 16, 2.0, 102, 102, 0, 0);
	pdf_display_use_mask(builder, number);
	add_black(builder);
	draw(builder);

	/* Alpha 102: 255 - 102 = 153. */
	check_pixel("a finer mask", 3, 0xff999999U);
}

/* Between the centres of a mask's pixels the level is linear. */
static void
test_interpolation(
	void)
{
	struct pdf_display_builder *builder;
	unsigned char number;

	/*
	 * Two pixels of 0 and 255, each 8 points wide and high.  The centre of
	 * x = 7 is at 7.5 / 8 - 0.5 = 0.4375 of the way from the first pixel's
	 * centre to the second's, that of x = 8 at 0.5625 of it.
	 */
	builder = make_builder();
	number = add_mask(builder, 2, 1, 0.125, 0, 255, 0, 0);
	pdf_display_use_mask(builder, number);
	add_black(builder);
	draw(builder);

	/* 255 * 0.4375 rounds with the half up to alpha 112, 255 * 0.5625 to 143. */
	check_pixel("the level before the middle", 7, 0xff8f8f8fU);
	check_pixel("the level after the middle", 8, 0xff707070U);
}

/* A mask with a parent shows what both let through. */
static void
test_parent(
	void)
{
	struct pdf_display_builder *builder;
	unsigned char parent;
	unsigned char number;

	/* Fills through a mask of 102 whose parent is another. */
	builder = make_builder();
	parent = add_mask(builder, 16, 8, 1.0, 102, 102, 0, 0);
	number = add_mask(builder, 16, 8, 1.0, 102, 102, 0, parent);
	pdf_display_use_mask(builder, number);
	add_black(builder);
	draw(builder);

	/* 255 * 0.4 * 0.4 = 40.8, alpha 41: 255 - 41 = 214. */
	check_row("a mask and its parent", 0xffd6d6d6U);
}

/* A mask without pixels is its outside level; number 0 leaves the masks. */
static void
test_empty(
	void)
{
	struct pdf_display_builder *builder;
	struct pdf_display_mask mask;
	unsigned char number;
	int error;

	/* Fills through a mask of no width that shows nothing. */
	builder = make_builder();
	number = add_mask(builder, 0, 0, 1.0, 0, 0, 0, 0);
	pdf_display_use_mask(builder, number);
	add_black(builder);
	draw(builder);

	/* Nothing is drawn. */
	check_row("a mask without pixels", 0xffffffffU);

	/* Fills after going back to no mask. */
	builder = make_builder();
	number = add_mask(builder, 0, 0, 1.0, 0, 0, 0, 0);
	pdf_display_use_mask(builder, number);
	add_black(builder);
	pdf_display_use_mask(builder, 0);
	add_black(builder);
	draw(builder);

	/* All black. */
	check_row("back to no mask", 0xff000000U);

	/* A parent that is not an earlier mask is refused. */
	builder = make_builder();
	memset(&mask, 0, sizeof(mask));
	mask.parent = 1;
	error = pdf_display_add_mask(builder, NULL, &mask, &number);
	check("a parent that is not a mask", error == EINVAL);
	pdf_display_free(builder);
}

/* An image is drawn through a mask. */
static void
test_image(
	void)
{
	struct pdf_display_builder *builder;
	struct pdf_display_item style;
	unsigned char *pixels;
	unsigned char number;
	int error;

	/* Two opaque red pixels. */
	pixels = make_red_pixels();

	/* Places them over the whole target. */
	make_style(&style);
	style.image_width = 2;
	style.image_height = 1;
	style.matrix[0] = (double)TARGET_WIDTH;
	style.matrix[3] = (double)TARGET_HEIGHT;

	/* Draws the image through a mask of 102. */
	builder = make_builder();
	number = add_mask(builder, 16, 8, 1.0, 102, 102, 0, 0);
	pdf_display_use_mask(builder, number);
	error = pdf_display_add_image(builder, pixels, &style);
	check("an image is added", error == 0);
	draw(builder);

	/* Red at alpha 102 over white: the others keep 255 - 102 = 153. */
	check_row("an image through a mask", 0xffff9999U);
}

/* A pattern's fill is drawn through a mask. */
static void
test_pattern(
	void)
{
	struct pdf_display_builder *builder;
	struct pdf_display_item style;
	unsigned char verbs[5];
	struct pdf_point points[4];
	unsigned char *pixels;
	unsigned char number;
	int error;

	/* Two opaque red pixels. */
	pixels = make_red_pixels();

	/* The list keeps them for its patterns. */
	builder = make_builder();
	error = pdf_display_keep_pixels(builder, pixels, 2, 1);
	check("a pattern's pixels are kept", error == 0);

	/* One repeat covers the whole target. */
	make_rectangle(verbs, points);
	make_style(&style);
	style.pixels = pixels;
	style.image_width = 2;
	style.image_height = 1;
	style.matrix[0] = (double)TARGET_WIDTH;
	style.matrix[3] = (double)TARGET_HEIGHT;

	/* Fills with the pattern through a mask of 102. */
	number = add_mask(builder, 16, 8, 1.0, 102, 102, 0, 0);
	pdf_display_use_mask(builder, number);
	error = pdf_display_add_pattern(builder, verbs, 5, points, 4, &style);
	check("a pattern is added", error == 0);
	draw(builder);

	/* As the image. */
	check_row("a pattern through a mask", 0xffff9999U);
}

/* A list holds so many masks and no more, and still draws. */
static void
test_limit(
	void)
{
	struct pdf_display_builder *builder;
	struct pdf_display_mask mask;
	unsigned char *levels;
	unsigned char number;
	int index;
	int error;

	/* Fills the list with masks that show everything. */
	builder = make_builder();
	number = 0;
	for (index = 0; index < PDF_DISPLAY_MASKS_MAX; index++)
		number = add_mask(builder, 1, 1, 1.0, 255, 255, 255, 0);
	check("the last mask's number", number == PDF_DISPLAY_MASKS_MAX);

	/* One more is refused, and its levels are freed. */
	memset(&mask, 0, sizeof(mask));
	mask.width = 1;
	mask.height = 1;
	mask.density = 1.0;
	levels = make_levels(1, 1, 0, 0);
	error = pdf_display_add_mask(builder, levels, &mask, &number);
	check("a mask past the limit", error == ENOTSUP);

	/* The list draws through the last one it took. */
	pdf_display_use_mask(builder, number);
	add_black(builder);
	draw(builder);
	check_row("after the limit", 0xff000000U);
}
