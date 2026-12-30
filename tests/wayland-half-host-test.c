/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the window keys' rules (half.c): which key with which
 * modifiers asks what, what a window does then, where a half of a work area
 * is, and where the pointer of a dragged window is at a side of its output.
 */

#include "half.h"

#include <stdio.h>
#include <string.h>

/* The evdev codes of the keys tried. */
#define TEST_F4		62U
#define TEST_PAD_DOT	83U
#define TEST_UP		103U
#define TEST_LEFT	105U
#define TEST_RIGHT	106U
#define TEST_DOWN	108U
#define TEST_DELETE	111U

/* One key tried with its modifiers, and what it asks. */
struct test_shortcut {
	uint32_t key;
	uint32_t modifiers;
	unsigned asked;
};

/* One window tried with what a key asks, and what it does. */
struct test_action {
	unsigned maximized;
	unsigned fullscreen;
	unsigned child;
	unsigned fixed;
	unsigned half;
	unsigned asked;
	unsigned action;
};

/*
 * One half tried: the side, the title bar's height above the body, the
 * window's smallest and largest sizes, whether it fits, and the frame.
 */
struct test_frame {
	unsigned side;
	int32_t title;
	int32_t limits[4];
	int fits;
	struct kwl_arrange_rect frame;
};

/*
 * The keys tried.  The modifiers are Shift 01, Caps Lock 02, Control 04,
 * Alt 08, Num Lock 10, Super 40 and AltGr 80.
 */
static const struct test_shortcut test_shortcuts[] = {
	{ TEST_UP, 0x09U, KWL_HALF_KEY_UP },
	{ TEST_UP, 0x1bU, KWL_HALF_KEY_UP },
	{ TEST_UP, 0x08U, KWL_HALF_KEY_NONE },
	{ TEST_UP, 0x01U, KWL_HALF_KEY_NONE },
	{ TEST_UP, 0x0dU, KWL_HALF_KEY_NONE },
	{ TEST_UP, 0x49U, KWL_HALF_KEY_NONE },
	{ TEST_UP, 0x40U, KWL_HALF_KEY_NONE },
	{ TEST_UP, 0x81U, KWL_HALF_KEY_NONE },
	{ TEST_UP, 0x89U, KWL_HALF_KEY_NONE },
	{ TEST_DOWN, 0x09U, KWL_HALF_KEY_DOWN },
	{ TEST_DOWN, 0x40U, KWL_HALF_KEY_NONE },
	{ TEST_DELETE, 0x09U, KWL_HALF_KEY_CLOSE },
	{ TEST_DELETE, 0x08U, KWL_HALF_KEY_NONE },
	{ TEST_DELETE, 0x0cU, KWL_HALF_KEY_NONE },
	{ TEST_F4, 0x08U, KWL_HALF_KEY_CLOSE },
	{ TEST_F4, 0x1aU, KWL_HALF_KEY_CLOSE },
	{ TEST_F4, 0x09U, KWL_HALF_KEY_NONE },
	{ TEST_F4, 0x0cU, KWL_HALF_KEY_NONE },
	{ TEST_LEFT, 0x09U, KWL_HALF_KEY_NONE },
	{ TEST_RIGHT, 0x09U, KWL_HALF_KEY_NONE },
	{ TEST_PAD_DOT, 0x09U, KWL_HALF_KEY_NONE },
	{ TEST_LEFT, 0x40U, KWL_HALF_KEY_LEFT },
	{ TEST_RIGHT, 0x40U, KWL_HALF_KEY_RIGHT },
	{ TEST_LEFT, 0x52U, KWL_HALF_KEY_LEFT },
	{ TEST_LEFT, 0x41U, KWL_HALF_KEY_NONE },
	{ TEST_RIGHT, 0x48U, KWL_HALF_KEY_NONE },
	{ TEST_LEFT, 0xc0U, KWL_HALF_KEY_NONE }
};

/*
 * The windows tried, as { maximized, fullscreen, child, fixed, half, asked,
 * action }: a window with a parent keeps as it is, any other one is
 * minimized by Down, and Up maximizes a plain window, floats a maximized one
 * and leaves a fullscreen one.  Left and Right put a window that can move to
 * a half of its output, or past the edge of its half to the display beside.
 */
static const struct test_action test_actions[] = {
	{ 0U, 0U, 0U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_UP, KWL_HALF_MAXIMIZE },
	{ 1U, 0U, 0U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_UP, KWL_HALF_FLOAT },
	{ 0U, 1U, 0U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_UP, KWL_HALF_KEEP },
	{ 1U, 1U, 0U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_UP, KWL_HALF_KEEP },
	{ 0U, 0U, 1U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_UP, KWL_HALF_KEEP },
	{ 1U, 0U, 1U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_UP, KWL_HALF_KEEP },
	{ 0U, 1U, 1U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_UP, KWL_HALF_KEEP },
	{ 1U, 1U, 1U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_UP, KWL_HALF_KEEP },
	{ 0U, 0U, 0U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_DOWN, KWL_HALF_MINIMIZE },
	{ 1U, 0U, 0U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_DOWN, KWL_HALF_MINIMIZE },
	{ 0U, 1U, 0U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_DOWN, KWL_HALF_MINIMIZE },
	{ 1U, 1U, 0U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_DOWN, KWL_HALF_MINIMIZE },
	{ 0U, 0U, 1U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_DOWN, KWL_HALF_KEEP },
	{ 1U, 0U, 1U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_DOWN, KWL_HALF_KEEP },
	{ 0U, 1U, 1U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_DOWN, KWL_HALF_KEEP },
	{ 1U, 1U, 1U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_DOWN, KWL_HALF_KEEP },

	/* A plain window, one in each half, and a maximized one. */
	{ 0U, 0U, 0U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_LEFT, KWL_HALF_TO_LEFT },
	{ 0U, 0U, 0U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_RIGHT, KWL_HALF_TO_RIGHT },
	{ 0U, 0U, 0U, 0U, KWL_HALF_LEFT, KWL_HALF_KEY_LEFT, KWL_HALF_BESIDE_LEFT },
	{ 0U, 0U, 0U, 0U, KWL_HALF_LEFT, KWL_HALF_KEY_RIGHT, KWL_HALF_TO_RIGHT },
	{ 0U, 0U, 0U, 0U, KWL_HALF_RIGHT, KWL_HALF_KEY_LEFT, KWL_HALF_TO_LEFT },
	{ 0U, 0U, 0U, 0U, KWL_HALF_RIGHT, KWL_HALF_KEY_RIGHT, KWL_HALF_BESIDE_RIGHT },
	{ 1U, 0U, 0U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_LEFT, KWL_HALF_TO_LEFT },
	{ 1U, 0U, 0U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_RIGHT, KWL_HALF_TO_RIGHT },

	/* A window of one size (maximized too), a dialog, a fullscreen one (from a half too). */
	{ 0U, 0U, 0U, 1U, KWL_HALF_NONE, KWL_HALF_KEY_LEFT, KWL_HALF_KEEP },
	{ 0U, 0U, 0U, 1U, KWL_HALF_NONE, KWL_HALF_KEY_RIGHT, KWL_HALF_KEEP },
	{ 1U, 0U, 0U, 1U, KWL_HALF_NONE, KWL_HALF_KEY_LEFT, KWL_HALF_KEEP },
	{ 1U, 0U, 0U, 1U, KWL_HALF_NONE, KWL_HALF_KEY_RIGHT, KWL_HALF_KEEP },
	{ 0U, 0U, 1U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_LEFT, KWL_HALF_KEEP },
	{ 0U, 0U, 1U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_RIGHT, KWL_HALF_KEEP },
	{ 0U, 1U, 0U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_LEFT, KWL_HALF_KEEP },
	{ 0U, 1U, 0U, 0U, KWL_HALF_NONE, KWL_HALF_KEY_RIGHT, KWL_HALF_KEEP },
	{ 0U, 1U, 0U, 0U, KWL_HALF_LEFT, KWL_HALF_KEY_LEFT, KWL_HALF_KEEP },
	{ 0U, 1U, 0U, 0U, KWL_HALF_LEFT, KWL_HALF_KEY_RIGHT, KWL_HALF_KEEP },

	/* A half changes nothing of Up and Down. */
	{ 0U, 0U, 0U, 0U, KWL_HALF_LEFT, KWL_HALF_KEY_UP, KWL_HALF_MAXIMIZE },
	{ 0U, 0U, 0U, 0U, KWL_HALF_LEFT, KWL_HALF_KEY_DOWN, KWL_HALF_MINIMIZE },
	{ 0U, 0U, 0U, 0U, KWL_HALF_RIGHT, KWL_HALF_KEY_UP, KWL_HALF_MAXIMIZE },
	{ 0U, 0U, 0U, 0U, KWL_HALF_RIGHT, KWL_HALF_KEY_DOWN, KWL_HALF_MINIMIZE }
};

/* The work area of the halves tried: 1440 wide under a bar, 860 high. */
static const struct kwl_arrange_rect test_area = { 0, 40, 1440, 860 };

/* The halves tried, as { side, title, limits, fits, frame }. */
static const struct test_frame test_frames[] = {
	{ KWL_HALF_LEFT, 52, { 0, 0, 0, 0 }, 1, { 8, 48, 708, 844 } },
	{ KWL_HALF_RIGHT, 52, { 0, 0, 0, 0 }, 1, { 724, 48, 708, 844 } },
	{ KWL_HALF_LEFT, 52, { 800, 0, 0, 0 }, 1, { 8, 48, 800, 844 } },
	{ KWL_HALF_RIGHT, 52, { 800, 0, 0, 0 }, 1, { 632, 48, 800, 844 } },
	{ KWL_HALF_RIGHT, 0, { 0, 0, 500, 600 }, 1, { 932, 48, 500, 600 } },
	{ KWL_HALF_LEFT, 52, { 0, 0, 500, 600 }, 1, { 8, 48, 500, 652 } },
	{ KWL_HALF_LEFT, 52, { 1424, 792, 0, 0 }, 1, { 8, 48, 1424, 844 } },
	{ KWL_HALF_LEFT, 52, { 1425, 0, 0, 0 }, 0, { 0, 0, 0, 0 } },
	{ KWL_HALF_LEFT, 52, { 0, 793, 0, 0 }, 0, { 0, 0, 0, 0 } }
};

/*
 * One place of the pointer tried: how many outputs there are, the dragged
 * window's output, the pointer, and the half it asks.
 */
struct test_edge {
	unsigned count;
	unsigned slot;
	int32_t x;
	int32_t y;
	unsigned side;
};

/* The outputs tried: the anchor's, and one beside it to the right, lower. */
static const struct kwl_plane_rect test_outputs[] = {
	{ 0, 0, 1440U, 900U },
	{ 1440, 100, 1280U, 720U }
};

/* The height of the system bar. */
#define TEST_BAR	44

/* The places of the pointer tried, as { count, slot, x, y, side }. */
static const struct test_edge test_edges[] = {
	{ 1U, 0U, 7, 300, KWL_HALF_LEFT },
	{ 1U, 0U, 8, 300, KWL_HALF_NONE },
	{ 1U, 0U, 1432, 300, KWL_HALF_RIGHT },
	{ 1U, 0U, 1431, 300, KWL_HALF_NONE },
	{ 1U, 0U, 0, 43, KWL_HALF_NONE },
	{ 1U, 0U, 0, 44, KWL_HALF_LEFT },
	{ 2U, 0U, 1439, 300, KWL_HALF_NONE },
	{ 2U, 0U, 1439, 60, KWL_HALF_RIGHT },
	{ 2U, 1U, 1441, 300, KWL_HALF_NONE },
	{ 2U, 1U, 2719, 300, KWL_HALF_RIGHT },
	{ 1U, 1U, 0, 300, KWL_HALF_NONE }
};

/* The checks failed. */
static unsigned test_failures;

static void check(int right, const char *what, unsigned row, unsigned got, unsigned wanted);
static void test_the_shortcuts(void);
static void test_the_actions(void);
static void test_the_frames(void);
static void test_the_edges(void);

/*
 * Runs the tests and tells whether all passed.
 */
int
main(void)
{
	/* Tries each rule. */
	test_the_shortcuts();
	test_the_actions();
	test_the_frames();
	test_the_edges();

	/* Reports a failure to the caller. */
	if (test_failures != 0U) {
		printf("wayland-half: FAIL\n");
		return 1;
	}

	/* Succeeded: every row was as expected. */
	printf("wayland-half: PASS\n");
	return 0;
}

/* Prints one row's verdict and counts a failure. */
static void
check(
	int right,
	const char *what,
	unsigned row,
	unsigned got,
	unsigned wanted)
{
	/* A row that answers as expected is said so. */
	if (right) {
		printf("ok %s row %u\n", what, row);
		return;
	}

	/* Counts the failure and says what came instead. */
	printf("NG %s row %u got %u wanted %u\n", what, row, got, wanted);
	test_failures++;
}

/* Tries every key of the table. */
static void
test_the_shortcuts(void)
{
	const struct test_shortcut *row;
	unsigned asked;
	unsigned index;

	/* Asks each key and compares the answer. */
	for (index = 0U; index < sizeof(test_shortcuts) / sizeof(test_shortcuts[0]); index++) {
		row = &test_shortcuts[index];
		asked = kwl_half_shortcut(row->key, row->modifiers);
		check(asked == row->asked, "shortcut", index, asked, row->asked);
	}
}

/* Tries every window of the table. */
static void
test_the_actions(void)
{
	const struct test_action *row;
	struct kwl_half_window window;
	unsigned action;
	unsigned index;

	/* Asks what each window does and compares the answer. */
	for (index = 0U; index < sizeof(test_actions) / sizeof(test_actions[0]); index++) {
		row = &test_actions[index];
		window.maximized = row->maximized;
		window.fullscreen = row->fullscreen;
		window.child = row->child;
		window.fixed = row->fixed;
		window.half = row->half;
		action = kwl_half_action(&window, row->asked);
		check(action == row->action, "action", index, action, row->action);
	}
}

/* Tries every half of the table. */
static void
test_the_frames(void)
{
	const struct test_frame *row;
	struct kwl_arrange_rect frame;
	unsigned index;
	int fits;
	int right;

	/* Places each half and compares the frame. */
	for (index = 0U; index < sizeof(test_frames) / sizeof(test_frames[0]); index++) {
		row = &test_frames[index];
		memset(&frame, 0, sizeof(frame));
		fits = kwl_half_frame(&test_area, row->side, row->title, row->limits, &frame);
		right = 0;
		if (fits == row->fits && !fits)
			right = 1;
		if (fits && row->fits &&
		    frame.x == row->frame.x &&
		    frame.y == row->frame.y &&
		    frame.width == row->frame.width &&
		    frame.height == row->frame.height)
			right = 1;
		check(right, "frame", index, (unsigned)frame.width, (unsigned)row->frame.width);
	}
}

/* Tries every place of the pointer of the table. */
static void
test_the_edges(void)
{
	const struct test_edge *row;
	unsigned side;
	unsigned index;

	/* Asks each place and compares the answer. */
	for (index = 0U; index < sizeof(test_edges) / sizeof(test_edges[0]); index++) {
		row = &test_edges[index];
		side = kwl_half_edge(test_outputs, row->count, row->slot, TEST_BAR, row->x, row->y);
		check(side == row->side, "edge", index, side, row->side);
	}
}
