/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the window keys' rules (half.c): which key with which
 * modifiers asks what, and what a window does then.
 */

#include "half.h"

#include <stdio.h>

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
	unsigned asked;
	unsigned action;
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
	{ TEST_PAD_DOT, 0x09U, KWL_HALF_KEY_NONE }
};

/*
 * The windows tried, as { maximized, fullscreen, child, asked, action }: a
 * window with a parent keeps as it is, any other one is minimized by Down,
 * and Up maximizes a plain window, floats a maximized one and leaves a
 * fullscreen one.
 */
static const struct test_action test_actions[] = {
	{ 0U, 0U, 0U, KWL_HALF_KEY_UP, KWL_HALF_MAXIMIZE },
	{ 1U, 0U, 0U, KWL_HALF_KEY_UP, KWL_HALF_FLOAT },
	{ 0U, 1U, 0U, KWL_HALF_KEY_UP, KWL_HALF_KEEP },
	{ 1U, 1U, 0U, KWL_HALF_KEY_UP, KWL_HALF_KEEP },
	{ 0U, 0U, 1U, KWL_HALF_KEY_UP, KWL_HALF_KEEP },
	{ 1U, 0U, 1U, KWL_HALF_KEY_UP, KWL_HALF_KEEP },
	{ 0U, 1U, 1U, KWL_HALF_KEY_UP, KWL_HALF_KEEP },
	{ 1U, 1U, 1U, KWL_HALF_KEY_UP, KWL_HALF_KEEP },
	{ 0U, 0U, 0U, KWL_HALF_KEY_DOWN, KWL_HALF_MINIMIZE },
	{ 1U, 0U, 0U, KWL_HALF_KEY_DOWN, KWL_HALF_MINIMIZE },
	{ 0U, 1U, 0U, KWL_HALF_KEY_DOWN, KWL_HALF_MINIMIZE },
	{ 1U, 1U, 0U, KWL_HALF_KEY_DOWN, KWL_HALF_MINIMIZE },
	{ 0U, 0U, 1U, KWL_HALF_KEY_DOWN, KWL_HALF_KEEP },
	{ 1U, 0U, 1U, KWL_HALF_KEY_DOWN, KWL_HALF_KEEP },
	{ 0U, 1U, 1U, KWL_HALF_KEY_DOWN, KWL_HALF_KEEP },
	{ 1U, 1U, 1U, KWL_HALF_KEY_DOWN, KWL_HALF_KEEP }
};

/* The checks failed. */
static unsigned test_failures;

static void check(int right, const char *what, unsigned row, unsigned got, unsigned wanted);
static void test_the_shortcuts(void);
static void test_the_actions(void);

/*
 * Runs the tests and tells whether all passed.
 */
int
main(void)
{
	/* Tries each rule. */
	test_the_shortcuts();
	test_the_actions();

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
		action = kwl_half_action(&window, row->asked);
		check(action == row->action, "action", index, action, row->action);
	}
}
