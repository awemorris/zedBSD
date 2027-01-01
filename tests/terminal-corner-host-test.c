/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Terminal in a window with rounded corners: no pixel of the
 * grid of characters is cut by the rounding at any screen scale, and the
 * settings' page lays its panels to the window's edges when the desktop
 * rounds the corners and keeps its margin when it does not.
 *
 *   sh tests/terminal-corner-host-test.sh
 */

#include "userland/desktop/terminal/settings-page.c"

#include <math.h>

/* The least and the largest scale tried, and the step between them, in 96ths. */
#define TEST_SCALE_LEAST	96U
#define TEST_SCALE_MOST		384U
#define TEST_SCALE_STEP		8U

/* The size of the page laid out, in the widgets' units. */
#define TEST_WIDTH		900U
#define TEST_HEIGHT		560U

static int test_failed;

static void test_check(int passed, const char *name);
static float test_cover(float radius, unsigned x, unsigned y);
static void test_grid(void);
static void test_page(int rounded, int margin);

/* Runs the tests; the last line tells the result. */
int
main(void)
{
	/* The grid, and the page in both kinds of window. */
	test_grid();
	test_page(1, 0);
	test_page(0, 12);

	/* The result. */
	if (test_failed != 0) {
		printf("terminal-corner: FAIL\n");
		return 1;
	}
	printf("terminal-corner: PASS\n");
	return 0;
}

/* Counts one check, and names it when it failed. */
static void
test_check(
	int passed,
	const char *name)
{
	/* A check that holds says nothing. */
	if (passed)
		return;
	test_failed++;
	printf("FAIL %s\n", name);
}

/*
 * Gives how much of a pixel near the window's top left corner the rounding
 * keeps (0 to 1), as the compositor's shader works it out (panel.frag).
 */
static float
test_cover(
	float radius,
	unsigned x,
	unsigned y)
{
	float across;
	float down;
	float cover;

	/* The distance from the corner's circle, whose centre is the radius in from both edges. */
	across = fmaxf(radius - ((float)x + 0.5f), 0.0f);
	down = fmaxf(radius - ((float)y + 0.5f), 0.0f);
	cover = 0.5f - (hypotf(across, down) - radius);

	/* Within nothing and the whole pixel. */
	cover = fminf(fmaxf(cover, 0.0f), 1.0f);
	return cover;
}

/* The grid's corner pixel, the nearest of the grid to the window's corner, is whole at every scale. */
static void
test_grid(void)
{
	unsigned scale;
	unsigned padding;
	float radius;
	float cover;
	char name[64];

	/* The padding as the run scales it, against the radius as the compositor does. */
	for (scale = TEST_SCALE_LEAST; scale <= TEST_SCALE_MOST; scale += TEST_SCALE_STEP) {
		padding = (TERMINAL_PADDING * scale + 48U) / 96U;
		radius = TEST_WINDOW_RADIUS * (float)scale / 96.0f;
		cover = test_cover(radius, padding, padding);
		(void)snprintf(name, sizeof(name), "the grid's corner at scale %u", scale);
		test_check(cover >= 1.0f, name);
	}
}

/* The panels' places in a window whose corners are rounded or not, with the margin expected round them. */
static void
test_page(
	int rounded,
	int margin)
{
	struct terminal_page_program program;
	struct kl_rect sidebar;
	struct kl_rect content;

	/* A page of the size. */
	memset(&program, 0, sizeof(program));
	program.rounded = rounded;
	page.program = &program;
	page.width = TEST_WIDTH;
	page.height = TEST_HEIGHT;
	page_layout(&sidebar, &content);

	/* The margin on all four sides, and the same space between the panels either way. */
	test_check(sidebar.x == margin && sidebar.y == margin, "the sidebar's corner");
	test_check(sidebar.height == (int)TEST_HEIGHT - 2 * margin, "the sidebar's height");
	test_check(sidebar.width == 196, "the sidebar's width");
	test_check(content.x == sidebar.x + sidebar.width + 12, "the space between the panels");
	test_check(content.y == margin, "the content's top");
	test_check(content.x + content.width == (int)TEST_WIDTH - margin, "the content's right edge");
	test_check(content.height == (int)TEST_HEIGHT - 2 * margin, "the content's height");
	page.program = NULL;
}
