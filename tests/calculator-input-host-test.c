/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the calculator's keypad (calculator/layout.c, keypad.c and
 * input.c): the places of the card and the keys in windows of many sizes,
 * the fingers and the mouse with the times given, and the typed characters.
 *
 *   calculator-input-host-test
 */

#include "userland/desktop/calculator/input.h"
#include "userland/desktop/calculator/keypad.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The failures printed; more are only counted. */
#define TEST_PRINTED_MAX	30

/* One window of the table of places, with the least size of its keys. */
struct test_window {
	int width;
	int height;
	int gap;
	struct kl_rect display;
	struct kl_rect keypad;
	int key_width;
	int key_height;
};

/* One typed text: what it does and the written expression after it. */
struct test_text {
	const char *text;
	enum calc_did did;
	const char *expression;
};

/*
 * The failures counted so far; the run fails when it is not zero.
 */
static int test_failures;

/*
 * The calculator under test; it is too large for the stack.
 */
static struct calc_engine test_engine;

/*
 * The places of the specification.
 */
static const struct test_window test_windows[] = {
	{320, 480, 10, {10, 10, 300, 163}, {10, 183, 300, 287}, 66, 49},
	{360, 540, 10, {10, 10, 340, 183}, {10, 203, 340, 327}, 76, 57},
	{360, 540, 8, {8, 8, 344, 183}, {8, 199, 344, 333}, 77, 58},
	{1200, 1000, 10, {10, 10, 1180, 450}, {10, 470, 1180, 520}, 286, 96}
};

/*
 * The typed characters, each on an expression "7".
 */
static const struct test_text test_texts[] = {
	{"0", CALC_DID_CHANGE, "70"},
	{"1", CALC_DID_CHANGE, "71"},
	{"2", CALC_DID_CHANGE, "72"},
	{"3", CALC_DID_CHANGE, "73"},
	{"4", CALC_DID_CHANGE, "74"},
	{"5", CALC_DID_CHANGE, "75"},
	{"6", CALC_DID_CHANGE, "76"},
	{"7", CALC_DID_CHANGE, "77"},
	{"8", CALC_DID_CHANGE, "78"},
	{"9", CALC_DID_CHANGE, "79"},
	{".", CALC_DID_CHANGE, "7."},
	{",", CALC_DID_CHANGE, "7."},
	{"+", CALC_DID_CHANGE, "7+"},
	{"-", CALC_DID_CHANGE, "7-"},
	{"*", CALC_DID_CHANGE, "7*"},
	{"x", CALC_DID_CHANGE, "7*"},
	{"X", CALC_DID_CHANGE, "7*"},
	{"\xc3\x97", CALC_DID_CHANGE, "7*"},
	{"/", CALC_DID_CHANGE, "7/"},
	{"\xc3\xb7", CALC_DID_CHANGE, "7/"},
	{"^", CALC_DID_CHANGE, "7^"},
	{"(", CALC_DID_CHANGE, "7("},
	{")", CALC_DID_NOTHING, "7"},
	{"%", CALC_DID_CHANGE, "7%"},
	{"!", CALC_DID_CHANGE, "7!"},
	{"=", CALC_DID_CHANGE, "7"},
	{"\xe3\x81\x82", CALC_DID_NOTHING, "7"},
	{"#", CALC_DID_NOTHING, "7"},
	{"", CALC_DID_NOTHING, "7"},
	{"12", CALC_DID_NOTHING, "7"},
	{"a", CALC_DID_NOTHING, "7"}
};

static void test_places(void);
static void test_place_one(const struct test_window *window);
static void test_sweep(void);
static void test_sweep_one(int width, int height, int gap, int usable);
static void test_history_places(void);
static void test_touch(void);
static void test_contacts(void);
static void test_repeat(void);
static void test_focus(void);
static void test_typed(void);
static void test_keys(void);
static void test_center(const struct calc_layout *layout, enum calc_key key, double *x, double *y);
static const struct calc_key_place *test_find(const struct calc_layout *layout, enum calc_key key);
static int test_down(struct calc_keypad *keypad, const struct calc_layout *layout, int32_t id, enum calc_key key, uint64_t now_us);
static enum calc_key test_up(struct calc_keypad *keypad, const struct calc_layout *layout, int32_t id, enum calc_key key);
static int test_overlap(const struct kl_rect *first, const struct kl_rect *second);
static int test_inside(const struct kl_rect *rect, int width, int height);
static void test_written(const char *what, const char *expected);
static void test_expect(int condition, const char *what);

/*
 * Runs the tests.
 */
int
main(void)
{
	/* The places, the fingers and the characters. */
	test_places();
	test_sweep();
	test_history_places();
	test_touch();
	test_contacts();
	test_repeat();
	test_focus();
	test_typed();
	test_keys();

	/* The verdict. */
	if (test_failures != 0) {
		printf("calculator-input-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	printf("calculator-input-host-test: PASS\n");
	return 0;
}

/* Checks the table of places. */
static void
test_places(void)
{
	size_t i;

	/* One window at a time. */
	for (i = 0; i < sizeof(test_windows) / sizeof(test_windows[0]); i++)
		test_place_one(&test_windows[i]);
}

/* Checks one window of the table. */
static void
test_place_one(
	const struct test_window *window)
{
	struct calc_layout layout;
	int least_width;
	int least_height;
	int i;

	calc_layout_make(&layout, window->width, window->height, window->gap, 0);
	if (memcmp(&layout.display, &window->display, sizeof(layout.display)) != 0 ||
	    memcmp(&layout.keypad, &window->keypad, sizeof(layout.keypad)) != 0) {
		printf("%dx%d: display %d,%d %dx%d keypad %d,%d %dx%d\n", window->width, window->height,
		    layout.display.x, layout.display.y, layout.display.width, layout.display.height,
		    layout.keypad.x, layout.keypad.y, layout.keypad.width, layout.keypad.height);
		test_expect(0, "cards");
	}

	/* The least key of the window. */
	least_width = 100000;
	least_height = 100000;
	for (i = 0; i < layout.key_count; i++) {
		if (layout.keys[i].rect.width < least_width)
			least_width = layout.keys[i].rect.width;
		if (layout.keys[i].rect.height < least_height)
			least_height = layout.keys[i].rect.height;
	}
	test_expect(layout.key_count == 20, "key count");
	if (least_width != window->key_width || least_height != window->key_height) {
		printf("%dx%d: least key %dx%d\n", window->width, window->height, least_width, least_height);
		test_expect(0, "key size");
	}

	/* The first and the last keys stand at the card's margins. */
	test_expect(layout.keys[0].key == CALC_KEY_CLEAR &&
	    layout.keys[0].rect.x == window->keypad.x + 8 &&
	    layout.keys[0].rect.y == window->keypad.y + 8, "first key");
	test_expect(layout.keys[19].key == CALC_KEY_EQUALS &&
	    layout.keys[19].rect.x + layout.keys[19].rect.width == window->keypad.x + window->keypad.width - 8 &&
	    layout.keys[19].rect.y + layout.keys[19].rect.height == window->keypad.y + window->keypad.height - 8, "last key");
}

/* Sweeps the window sizes. */
static void
test_sweep(void)
{
	int width;
	int height;

	/* Usable sizes keep every key large enough and apart. */
	for (width = 320; width <= 1920; width += 7) {
		for (height = 480; height <= 1200; height += 7) {
			test_sweep_one(width, height, 10, 1);
			test_sweep_one(width, height, 8, 1);
		}
	}

	/* Smaller ones still give rectangles. */
	for (width = 1; width <= 319; width += 13) {
		for (height = 1; height <= 479; height += 13)
			test_sweep_one(width, height, 10, 0);
	}
	test_sweep_one(200, 300, 10, 2);
}

/* Checks one size: 1 for a usable window, 2 for keys apart at a smaller one, 0 for sizes only. */
static void
test_sweep_one(
	int width,
	int height,
	int gap,
	int usable)
{
	struct calc_layout layout;
	const struct kl_rect *rect;
	int seen[CALC_KEYS];
	int bad;
	int i;
	int j;

	calc_layout_make(&layout, width, height, gap, 0);
	bad = 0;
	if (layout.display.width < 1 || layout.display.height < 1 ||
	    layout.keypad.width < 1 || layout.keypad.height < 1)
		bad = 1;
	memset(seen, 0, sizeof(seen));
	for (i = 0; i < layout.key_count; i++) {
		rect = &layout.keys[i].rect;
		seen[layout.keys[i].key]++;
		if (rect->width < 1 || rect->height < 1)
			bad = 1;
		if (usable == 1 && (rect->width < 48 || rect->height < 48 || test_inside(rect, width, height) == 0))
			bad = 1;
		for (j = 0; usable != 0 && j < i; j++) {
			if (test_overlap(rect, &layout.keys[j].rect) != 0)
				bad = 1;
		}
		if (usable == 1 && test_overlap(rect, &layout.display) != 0)
			bad = 1;
	}
	for (i = CALC_KEY_0; i < CALC_KEYS; i++) {
		if (seen[i] != 1)
			bad = 1;
	}
	if (usable == 1 && (test_inside(&layout.display, width, height) == 0 ||
	    test_inside(&layout.keypad, width, height) == 0 || test_overlap(&layout.display, &layout.keypad) != 0))
		bad = 1;
	if (usable == 2 && layout.display.height != 70)
		bad = 1;

	if (bad != 0) {
		printf("%dx%d gap %d\n", width, height, gap);
		test_expect(0, "sweep");
	}
}

/* Checks where the history stands: a pane at the right, or the keys' place. */
static void
test_history_places(void)
{
	struct calc_layout layout;
	struct calc_layout_wish wish;
	const struct kl_rect *rect;
	int bad;
	int i;

	/* Nowhere: without a wish, or with an empty one, there is no history. */
	calc_layout_make(&layout, 720, 540, 10, 0);
	test_expect(layout.history.width == 0, "no history without a wish");
	memset(&wish, 0, sizeof(wish));
	calc_layout_make(&layout, 720, 540, 10, &wish);
	test_expect(layout.history.width == 0 && layout.key_count == 20, "no history wished");
	test_expect(layout.keypad.width == 700, "cards full width");

	/* In a pane: at the right edge inside the margin, the cards at its left. */
	wish.history_width = 260;
	calc_layout_make(&layout, 720, 540, 10, &wish);
	test_expect(layout.history.x == 450 && layout.history.y == 10, "pane place");
	test_expect(layout.history.width == 260 && layout.history.height == 520, "pane size");
	test_expect(layout.display.x == 10 && layout.display.width == 430, "display narrowed");
	test_expect(layout.keypad.x == 10 && layout.keypad.width == 430, "keypad narrowed");
	test_expect(layout.key_count == 20, "keys beside the pane");
	bad = 0;
	for (i = 0; i < layout.key_count; i++) {
		rect = &layout.keys[i].rect;
		if (rect->x + rect->width > 440 || test_overlap(rect, &layout.history) != 0)
			bad = 1;
	}
	test_expect(bad == 0, "keys inside the narrowed card");

	/* Over the keys: the keys' card holds the history and no key; the width is not used. */
	wish.history_over = 1;
	calc_layout_make(&layout, 360, 540, 10, &wish);
	test_expect(layout.history.x == 10 && layout.history.y == 203, "over place");
	test_expect(layout.history.width == 340 && layout.history.height == 327, "over size");
	test_expect(layout.keypad.width == 340 && layout.display.height == 183, "display stays");
	test_expect(layout.key_count == 0, "no key under the history");
	test_expect(calc_layout_key_at(&layout, 180.0, 400.0) == -1, "no key at a place");
}

/* Presses, moves and lifts one finger and the mouse. */
static void
test_touch(void)
{
	struct calc_layout layout;
	struct calc_keypad keypad;
	const struct calc_key_place *place;
	enum calc_key key;
	double x;
	double y;
	int took;
	int changed;

	calc_layout_make(&layout, 360, 540, 10, 0);
	memset(&keypad, 0, sizeof(keypad));

	/* Pressed and lifted on the same key: it is entered at the lift. */
	test_expect(test_down(&keypad, &layout, 0, CALC_KEY_7, 0) == 1, "down");
	test_expect(calc_keypad_pressed(&keypad, CALC_KEY_7) == 1, "pressed");
	test_center(&layout, CALC_KEY_7, &x, &y);
	key = calc_keypad_up(&keypad, &layout, 0, x, y, &took);
	test_expect(key == CALC_KEY_7 && took == 1, "tap");
	test_expect(calc_keypad_pressed(&keypad, CALC_KEY_7) == 0, "released");

	/* Moved out: not pressed; back in: pressed again; lifted outside: nothing. */
	test_down(&keypad, &layout, 3, CALC_KEY_5, 0);
	changed = calc_keypad_motion(&keypad, &layout, 3, 0.0, 0.0);
	test_expect(changed == 1 && calc_keypad_pressed(&keypad, CALC_KEY_5) == 0, "out");
	test_center(&layout, CALC_KEY_5, &x, &y);
	changed = calc_keypad_motion(&keypad, &layout, 3, x, y);
	test_expect(changed == 1 && calc_keypad_pressed(&keypad, CALC_KEY_5) == 1, "back");
	changed = calc_keypad_motion(&keypad, &layout, 3, x + 1.0, y);
	test_expect(changed == 0, "still");
	key = calc_keypad_up(&keypad, &layout, 3, 0.0, 0.0, &took);
	test_expect(key == CALC_KEY_NONE && took == 1, "lift outside");

	/* The lift's place counts, not the last motion's. */
	test_down(&keypad, &layout, 4, CALC_KEY_5, 0);
	test_center(&layout, CALC_KEY_6, &x, &y);
	key = calc_keypad_up(&keypad, &layout, 4, x, y, &took);
	test_expect(key == CALC_KEY_NONE && took == 1, "lift on another");

	/* The card's edge and the gap between keys take nothing. */
	test_expect(calc_keypad_down(&keypad, &layout, 0, (double)layout.keypad.x + 2.0, (double)layout.keypad.y + 2.0, 0) == 0, "edge");
	place = test_find(&layout, CALC_KEY_7);
	test_expect(calc_keypad_down(&keypad, &layout, 0, (double)(place->rect.x + place->rect.width) + 2.0,
	    (double)place->rect.y + 2.0, 0) == 0, "gap");
	test_expect(calc_layout_key_at(&layout, (double)place->rect.x, (double)place->rect.y) >= 0, "left top");
	test_expect(calc_layout_key_at(&layout, (double)(place->rect.x + place->rect.width), (double)place->rect.y) < 0,
	    "right");
	key = calc_keypad_up(&keypad, &layout, 9, x, y, &took);
	test_expect(key == CALC_KEY_NONE && took == 0, "unknown contact");

	/* The mouse hovers over a key and leaves it. */
	test_center(&layout, CALC_KEY_8, &x, &y);
	changed = calc_keypad_motion(&keypad, &layout, CALC_CONTACT_MOUSE, x, y);
	test_expect(changed == 1 && keypad.hover == CALC_KEY_8, "hover");
	calc_keypad_down(&keypad, &layout, CALC_CONTACT_MOUSE, x, y, 0);
	calc_keypad_motion(&keypad, &layout, CALC_CONTACT_MOUSE, 0.0, 0.0);
	test_expect(keypad.hover == CALC_KEY_8, "hover held");
	key = calc_keypad_up(&keypad, &layout, CALC_CONTACT_MOUSE, 0.0, 0.0, &took);
	test_expect(key == CALC_KEY_NONE && keypad.hover == CALC_KEY_NONE, "hover gone");
	calc_keypad_motion(&keypad, &layout, CALC_CONTACT_MOUSE, x, y);
	changed = calc_keypad_motion(&keypad, &layout, CALC_CONTACT_MOUSE, 1.0, 1.0);
	test_expect(changed == 1 && keypad.hover == CALC_KEY_NONE, "hover left");

	/* A finger does not hover. */
	changed = calc_keypad_motion(&keypad, &layout, 2, x, y);
	test_expect(changed == 0 && keypad.hover == CALC_KEY_NONE, "no hover");
}

/* Follows several fingers at once, their limit and a cancel. */
static void
test_contacts(void)
{
	struct calc_layout layout;
	struct calc_keypad keypad;
	enum calc_key first;
	enum calc_key second;
	int i;
	int taken;
	double x;
	double y;
	int took;

	calc_layout_make(&layout, 360, 540, 10, 0);
	memset(&keypad, 0, sizeof(keypad));

	/* A second finger comes before the first leaves: both enter, in the lifts' order. */
	test_down(&keypad, &layout, 0, CALC_KEY_7, 0);
	test_down(&keypad, &layout, 1, CALC_KEY_8, 0);
	first = test_up(&keypad, &layout, 0, CALC_KEY_7);
	second = test_up(&keypad, &layout, 1, CALC_KEY_8);
	test_expect(first == CALC_KEY_7 && second == CALC_KEY_8, "two fingers");

	/* The same key under two fingers is entered twice. */
	test_down(&keypad, &layout, 5, CALC_KEY_2, 0);
	test_down(&keypad, &layout, 17, CALC_KEY_2, 0);
	first = test_up(&keypad, &layout, 5, CALC_KEY_2);
	test_expect(calc_keypad_pressed(&keypad, CALC_KEY_2) == 1, "still pressed");
	second = test_up(&keypad, &layout, 17, CALC_KEY_2);
	test_expect(first == CALC_KEY_2 && second == CALC_KEY_2, "same key twice");

	/* Ten fingers are followed, an eleventh is not; the mouse still is. */
	for (i = 0; i < 10; i++)
		test_expect(test_down(&keypad, &layout, i, CALC_KEY_1, 0) == 1, "ten");
	taken = test_down(&keypad, &layout, 10, CALC_KEY_3, 0);
	test_expect(taken == 0, "eleventh");
	test_expect(test_down(&keypad, &layout, CALC_CONTACT_MOUSE, CALC_KEY_3, 0) == 1, "mouse beside ten");

	/* A cancel lets every finger go and enters nothing. */
	calc_keypad_cancel(&keypad);
	test_expect(calc_keypad_pressed(&keypad, CALC_KEY_1) == 0 && keypad.hover == CALC_KEY_NONE, "cancel");
	test_center(&layout, CALC_KEY_1, &x, &y);
	first = calc_keypad_up(&keypad, &layout, 0, x, y, &took);
	test_expect(first == CALC_KEY_NONE && took == 0, "after cancel");
}

/* Holds Backspace, which repeats while it stays on the key. */
static void
test_repeat(void)
{
	struct calc_layout layout;
	struct calc_keypad keypad;
	enum calc_key key;
	double x;
	double y;
	int took;

	calc_layout_make(&layout, 360, 540, 10, 0);
	memset(&keypad, 0, sizeof(keypad));
	test_center(&layout, CALC_KEY_DELETE, &x, &y);

	/* A short press enters once, at the lift. */
	test_expect(calc_keypad_wait(&keypad, 0) == -1, "no wait");
	test_down(&keypad, &layout, 0, CALC_KEY_DELETE, 1000);
	test_expect(calc_keypad_wait(&keypad, 1000) == 400, "first wait");
	test_expect(calc_keypad_repeat(&keypad, 400999) == CALC_KEY_NONE, "not yet");
	test_expect(calc_keypad_wait(&keypad, 400999) == 1, "wait rounds up");
	key = calc_keypad_up(&keypad, &layout, 0, x, y, &took);
	test_expect(key == CALC_KEY_DELETE, "short press");

	/* Held: once at 400 ms, then every 60 ms, one a call; the lift enters nothing. */
	test_down(&keypad, &layout, 0, CALC_KEY_DELETE, 1000);
	test_expect(calc_keypad_repeat(&keypad, 401000) == CALC_KEY_DELETE, "repeat");
	test_expect(calc_keypad_repeat(&keypad, 401000) == CALC_KEY_NONE, "one at a time");
	test_expect(calc_keypad_wait(&keypad, 401000) == 60, "next wait");
	test_expect(calc_keypad_repeat(&keypad, 461000) == CALC_KEY_DELETE, "second");
	test_expect(calc_keypad_repeat(&keypad, 1000000) == CALC_KEY_DELETE, "late");
	test_expect(calc_keypad_repeat(&keypad, 1000000) == CALC_KEY_NONE, "no catching up");
	key = calc_keypad_up(&keypad, &layout, 0, x, y, &took);
	test_expect(key == CALC_KEY_NONE && took == 1, "lift after repeat");

	/* Moved out, it stops; back in, it goes on 60 ms later. */
	test_down(&keypad, &layout, 0, CALC_KEY_DELETE, 0);
	test_expect(calc_keypad_repeat(&keypad, 400000) == CALC_KEY_DELETE, "out: first");
	calc_keypad_motion(&keypad, &layout, 0, 0.0, 0.0);
	test_expect(calc_keypad_wait(&keypad, 500000) == -1, "out: no wait");
	test_expect(calc_keypad_repeat(&keypad, 900000) == CALC_KEY_NONE, "out: stopped");
	calc_keypad_motion(&keypad, &layout, 0, x, y);
	test_expect(calc_keypad_wait(&keypad, 900000) == 0, "back: arm now");
	test_expect(calc_keypad_repeat(&keypad, 900000) == CALC_KEY_NONE, "back: not at once");
	test_expect(calc_keypad_wait(&keypad, 900000) == 60, "back: wait");
	test_expect(calc_keypad_repeat(&keypad, 960000) == CALC_KEY_DELETE, "back: again");
	calc_keypad_cancel(&keypad);

	/* Other keys do not repeat. */
	test_down(&keypad, &layout, 0, CALC_KEY_5, 0);
	test_expect(calc_keypad_wait(&keypad, 0) == -1, "digit: no wait");
	test_expect(calc_keypad_repeat(&keypad, 10000000) == CALC_KEY_NONE, "digit: no repeat");
}

/* Moves the keyboard's focus. */
static void
test_focus(void)
{
	static const struct {
		int columns;
		int rows;
		enum calc_key key;
	} moves[] = {
		{1, 0, CALC_KEY_CLEAR},
		{-1, 0, CALC_KEY_CLEAR},
		{0, -1, CALC_KEY_CLEAR},
		{1, 0, CALC_KEY_PARENTHESIS},
		{0, 1, CALC_KEY_8},
		{0, 1, CALC_KEY_5},
		{5, 0, CALC_KEY_SUBTRACT},
		{1, 0, CALC_KEY_SUBTRACT},
		{0, 5, CALC_KEY_EQUALS},
		{0, 1, CALC_KEY_EQUALS},
		{-2, 0, CALC_KEY_POINT},
		{0, -1, CALC_KEY_2},
		{-1, -1, CALC_KEY_4}
	};
	struct calc_layout layout;
	struct calc_keypad keypad;
	size_t i;

	/* The first move gives the first key; after it, moves stop at the edges. */
	calc_layout_make(&layout, 360, 540, 10, 0);
	memset(&keypad, 0, sizeof(keypad));
	for (i = 0; i < sizeof(moves) / sizeof(moves[0]); i++) {
		calc_keypad_focus_move(&keypad, &layout, moves[i].columns, moves[i].rows);
		if (keypad.focus != moves[i].key) {
			printf("move %lu: key %d\n", (unsigned long)i, (int)keypad.focus);
			test_expect(0, "focus");
		}
	}
}

/* Types each character after "7". */
static void
test_typed(void)
{
	const struct test_text *row;
	enum calc_did did;
	size_t i;

	/* One character at a time on a new expression. */
	for (i = 0; i < sizeof(test_texts) / sizeof(test_texts[0]); i++) {
		row = &test_texts[i];
		calc_engine_init(&test_engine);
		calc_input_text(&test_engine, "7");
		did = calc_input_text(&test_engine, row->text);
		if (did != row->did) {
			printf("\"%s\": did %d\n", row->text, (int)did);
			test_expect(0, "did");
		}
		test_written(row->text, row->expression);
	}

	/* A calculation is told apart from other changes. */
	calc_engine_init(&test_engine);
	test_expect(calc_input_text(&test_engine, "=") == CALC_DID_NOTHING, "= on empty");
	calc_input_text(&test_engine, "1");
	calc_input_text(&test_engine, "+");
	test_expect(calc_input_text(&test_engine, "=") == CALC_DID_CHANGE, "= unfinished");
	test_expect(calc_input_text(&test_engine, "=") == CALC_DID_NOTHING, "= unfinished again");
	calc_input_text(&test_engine, "2");
	test_expect(calc_input_text(&test_engine, "=") == CALC_DID_ANSWER, "= answer");
	test_expect(calc_input_text(&test_engine, "=") == CALC_DID_NOTHING, "= again");
}

/* Enters keys of the keypad. */
static void
test_keys(void)
{
	static const enum calc_key keys[] = {
		CALC_KEY_PARENTHESIS, CALC_KEY_1, CALC_KEY_POINT, CALC_KEY_5, CALC_KEY_ADD, CALC_KEY_2,
		CALC_KEY_PARENTHESIS, CALC_KEY_MULTIPLY, CALC_KEY_3, CALC_KEY_SUBTRACT, CALC_KEY_4,
		CALC_KEY_DIVIDE, CALC_KEY_6, CALC_KEY_7, CALC_KEY_8, CALC_KEY_9, CALC_KEY_0, CALC_KEY_PERCENT
	};
	size_t i;
	enum calc_did did;

	/* Each key enters its item. */
	calc_engine_init(&test_engine);
	for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		did = calc_input_key(&test_engine, keys[i]);
		test_expect(did == CALC_DID_CHANGE, "key");
	}
	test_written("keys", "(1.5+2)*3-4/67890%");

	/* Backspace, equals and clear. */
	test_expect(calc_input_key(&test_engine, CALC_KEY_DELETE) == CALC_DID_CHANGE, "delete");
	test_written("delete", "(1.5+2)*3-4/67890");
	test_expect(calc_input_key(&test_engine, CALC_KEY_EQUALS) == CALC_DID_ANSWER, "equals");
	test_expect(calc_input_key(&test_engine, CALC_KEY_CLEAR) == CALC_DID_CHANGE, "clear");
	test_written("clear", "");
	test_expect(calc_input_key(&test_engine, CALC_KEY_CLEAR) == CALC_DID_NOTHING, "clear empty");
	test_expect(calc_input_key(&test_engine, CALC_KEY_DELETE) == CALC_DID_NOTHING, "delete empty");
	test_expect(calc_input_key(&test_engine, CALC_KEY_NONE) == CALC_DID_NOTHING, "no key");
}

/* Gives the middle of a key. */
static void
test_center(
	const struct calc_layout *layout,
	enum calc_key key,
	double *x,
	double *y)
{
	const struct calc_key_place *place;

	place = test_find(layout, key);
	*x = (double)(place->rect.x + place->rect.width / 2);
	*y = (double)(place->rect.y + place->rect.height / 2);
}

/* Gives a key's place; the first place when it is not there. */
static const struct calc_key_place *
test_find(
	const struct calc_layout *layout,
	enum calc_key key)
{
	int i;

	for (i = 0; i < layout->key_count; i++) {
		if (layout->keys[i].key == key)
			return &layout->keys[i];
	}

	test_expect(0, "no such key");
	return &layout->keys[0];
}

/* Presses in the middle of a key. */
static int
test_down(
	struct calc_keypad *keypad,
	const struct calc_layout *layout,
	int32_t id,
	enum calc_key key,
	uint64_t now_us)
{
	double x;
	double y;
	int taken;

	test_center(layout, key, &x, &y);
	taken = calc_keypad_down(keypad, layout, id, x, y, now_us);

	return taken;
}

/* Lifts a contact in the middle of a key. */
static enum calc_key
test_up(
	struct calc_keypad *keypad,
	const struct calc_layout *layout,
	int32_t id,
	enum calc_key key)
{
	enum calc_key entered;
	double x;
	double y;
	int took;

	test_center(layout, key, &x, &y);
	entered = calc_keypad_up(keypad, layout, id, x, y, &took);

	return entered;
}

/* Tells whether two rectangles share a point. */
static int
test_overlap(
	const struct kl_rect *first,
	const struct kl_rect *second)
{
	if (first->x + first->width <= second->x || second->x + second->width <= first->x)
		return 0;
	if (first->y + first->height <= second->y || second->y + second->height <= first->y)
		return 0;

	return 1;
}

/* Tells whether a rectangle lies within the window. */
static int
test_inside(
	const struct kl_rect *rect,
	int width,
	int height)
{
	if (rect->x < 0 || rect->y < 0)
		return 0;
	if (rect->x + rect->width > width || rect->y + rect->height > height)
		return 0;

	return 1;
}

/* Compares the calculator's expression. */
static void
test_written(
	const char *what,
	const char *expected)
{
	char text[CALC_TEXT_ROOM];

	calc_expression_write(&test_engine.expression, text, sizeof(text));
	if (strcmp(text, expected) != 0) {
		printf("%s: \"%s\", expected \"%s\"\n", what, text, expected);
		test_expect(0, "expression");
	}
}

/* Counts a failed expectation and prints the first ones. */
static void
test_expect(
	int condition,
	const char *what)
{
	/* Only the first few are printed. */
	if (condition != 0)
		return;
	test_failures++;
	if (test_failures <= TEST_PRINTED_MAX)
		printf("FAIL %s\n", what);
}
