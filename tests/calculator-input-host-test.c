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
static void test_scientific_places(void);
static void test_scientific_one(int width, int height, int gap);
static void test_scientific_focus(void);
static int test_has(const struct calc_layout *layout, enum calc_key key);
static void test_scientific_keys(void);
static void test_after_answer(enum calc_key key, enum calc_did did, const char *expected);
static void test_names_typed(void);
static void test_type(const char *text);
static void test_random(void);
static int test_letters_begin_names(void);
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
	test_scientific_places();
	test_scientific_focus();
	test_scientific_keys();
	test_names_typed();
	test_random();

	/* The verdict. */
	if (test_failures != 0) {
		printf("calculator-input-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every case held. */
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
	int display;
	int keypad;

	/* The layout against the table's cards. */
	calc_layout_make(&layout, window->width, window->height, window->gap, 0);
	display = memcmp(&layout.display, &window->display, sizeof(layout.display));
	keypad = memcmp(&layout.keypad, &window->keypad, sizeof(layout.keypad));
	if (display != 0 || keypad != 0) {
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

		/* And the shortest. */
		if (layout.keys[i].rect.height < least_height)
			least_height = layout.keys[i].rect.height;
	}

	/* The Basic keys, all of them. */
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

	/* One size where the keys still stand apart. */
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
	int inside;
	int keypad_inside;
	int overlaps;
	int wanted;

	/* Even a size too small is laid out with cards that have a size. */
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

		/* Its key's size and place. */
		inside = test_inside(rect, width, height);
		if (usable == 1 &&
		    (rect->width < 48 || rect->height < 48 || inside == 0))
			bad = 1;

		/* No two keys overlap. */
		for (j = 0; usable != 0 && j < i; j++) {
			overlaps = test_overlap(rect, &layout.keys[j].rect);
			if (overlaps != 0)
				bad = 1;
		}

		/* Nor over the display. */
		overlaps = test_overlap(rect, &layout.display);
		if (usable == 1 && overlaps != 0)
			bad = 1;
	}

	/* Every key of Basic once, and no other. */
	for (i = CALC_KEY_0; i < CALC_KEYS; i++) {
		wanted = 0;
		if (i <= CALC_KEY_EQUALS)
			wanted = 1;

		/* A Basic key is there once, another not at all. */
		if (seen[i] != wanted)
			bad = 1;
	}

	/* A usable window has its two cards inside it and apart. */
	inside = test_inside(&layout.display, width, height);
	keypad_inside = test_inside(&layout.keypad, width, height);
	overlaps = test_overlap(&layout.display, &layout.keypad);
	if (usable == 1 &&
	    (inside == 0 || keypad_inside == 0 || overlaps != 0))
		bad = 1;
	if (usable == 2 && layout.display.height != 70)
		bad = 1;

	/* Reports the size. */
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
	int overlaps;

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
		overlaps = test_overlap(rect, &layout.history);
		if (rect->x + rect->width > 440 || overlaps != 0)
			bad = 1;
	}

	/* The keys stay inside the card. */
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

	/* A layout for the keypad to be pressed on. */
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

	/* A layout to press keys on. */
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

	/* An eleventh finger is not followed. */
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

	/* A layout with Backspace to hold. */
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
		calc_input_text(&test_engine, "7", 0);
		did = calc_input_text(&test_engine, row->text, 0);
		if (did != row->did) {
			printf("\"%s\": did %d\n", row->text, (int)did);
			test_expect(0, "did");
		}

		/* The expression that the text typed. */
		test_written(row->text, row->expression);
	}

	/* A calculation is told apart from other changes. */
	calc_engine_init(&test_engine);
	test_expect(calc_input_text(&test_engine, "=", 0) == CALC_DID_NOTHING, "= on empty");
	calc_input_text(&test_engine, "1", 0);
	calc_input_text(&test_engine, "+", 0);
	test_expect(calc_input_text(&test_engine, "=", 0) == CALC_DID_CHANGE, "= unfinished");
	test_expect(calc_input_text(&test_engine, "=", 0) == CALC_DID_NOTHING, "= unfinished again");
	calc_input_text(&test_engine, "2", 0);
	test_expect(calc_input_text(&test_engine, "=", 0) == CALC_DID_ANSWER, "= answer");
	test_expect(calc_input_text(&test_engine, "=", 0) == CALC_DID_NOTHING, "= again");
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
		did = calc_input_key(&test_engine, keys[i], 0);
		test_expect(did == CALC_DID_CHANGE, "key");
	}

	/* The keys made their expression. */
	test_written("keys", "(1.5+2)*3-4/67890%");

	/* Backspace, equals and clear. */
	test_expect(calc_input_key(&test_engine, CALC_KEY_DELETE, 0) == CALC_DID_CHANGE, "delete");
	test_written("delete", "(1.5+2)*3-4/67890");
	test_expect(calc_input_key(&test_engine, CALC_KEY_EQUALS, 0) == CALC_DID_ANSWER, "equals");
	test_expect(calc_input_key(&test_engine, CALC_KEY_CLEAR, 0) == CALC_DID_CHANGE, "clear");
	test_written("clear", "");
	test_expect(calc_input_key(&test_engine, CALC_KEY_CLEAR, 0) == CALC_DID_NOTHING, "clear empty");
	test_expect(calc_input_key(&test_engine, CALC_KEY_DELETE, 0) == CALC_DID_NOTHING, "delete empty");
	test_expect(calc_input_key(&test_engine, CALC_KEY_NONE, 0) == CALC_DID_NOTHING, "no key");
}

/* The places of the Scientific keys, wide and folded. */
static void
test_scientific_places(void)
{
	static const struct calc_layout_wish wish = {0, 0, 1, 0};
	static const struct calc_layout_wish functions = {0, 0, 1, 1};
	struct calc_layout layout;
	const struct calc_key_place *left;
	const struct calc_key_place *right;
	int least;
	int width;
	int height;
	int i;

	/* A card of 580 holds both groups, 14 apart, keys of 56. */
	calc_layout_make(&layout, 596, 540, 8, &wish);
	test_expect(layout.folded == 0 && layout.key_count == 45, "wide at 580");
	least = 100000;
	for (i = 0; i < layout.key_count; i++) {
		if (layout.keys[i].rect.width < least)
			least = layout.keys[i].rect.width;
	}

	/* The keys are 56 wide. */
	test_expect(least == 56, "keys of 56");
	left = test_find(&layout, CALC_KEY_FACTORIAL);
	right = test_find(&layout, CALC_KEY_CLEAR);
	test_expect(right->rect.x - (left->rect.x + left->rect.width) == 14, "the groups apart");
	left = test_find(&layout, CALC_KEY_INVERSE);
	right = test_find(&layout, CALC_KEY_UNIT);
	test_expect(right->rect.x - (left->rect.x + left->rect.width) == 6, "keys 6 apart");
	right = test_find(&layout, CALC_KEY_DIVIDE);
	test_expect(right->rect.x + right->rect.width == layout.keypad.x + layout.keypad.width - 8, "right margin");

	/* A unit narrower shows the digits, with the key of the functions. */
	calc_layout_make(&layout, 595, 540, 8, &wish);
	test_expect(layout.folded == 1 && layout.key_count == 21, "folded digits");
	test_expect(test_has(&layout, CALC_KEY_FUNCTIONS) != 0 && test_has(&layout, CALC_KEY_SIN) == 0, "digits shown");
	calc_layout_make(&layout, 595, 540, 8, &functions);
	test_expect(layout.folded == 1 && layout.key_count == 25, "folded functions");
	test_expect(test_has(&layout, CALC_KEY_DIGITS) != 0 && test_has(&layout, CALC_KEY_SIN) != 0, "functions shown");
	test_expect(test_has(&layout, CALC_KEY_EXPONENT) == 0, "Digits in the place of EXP");

	/* Basic is as before even where the functions are asked for. */
	calc_layout_make(&layout, 800, 540, 8, NULL);
	test_expect(layout.folded == 0 && layout.key_count == 20, "Basic");

	/* Every width and height of a range. */
	for (width = 320; width <= 1920; width += 7) {
		for (height = 480; height <= 1200; height += 97) {
			test_scientific_one(width, height, 10);
			test_scientific_one(width, height, 8);
		}
	}
}

/* One window: no overlap, keys of 48 or more, and every key in one group or the other. */
static void
test_scientific_one(
	int width,
	int height,
	int gap)
{
	struct calc_layout_wish wish = {0, 0, 1, 0};
	struct calc_layout layout;
	int seen[CALC_KEYS];
	int groups;
	int group;
	int key;
	int i;
	int j;
	int inside;

	/* No key seen yet. */
	memset(seen, 0, sizeof(seen));
	groups = 1;
	for (group = 0; group < groups; group++) {
		wish.functions = group;
		calc_layout_make(&layout, width, height, gap, &wish);
		if (layout.folded != 0)
			groups = 2;

		/* Each key of the group shown. */
		for (i = 0; i < layout.key_count; i++) {
			seen[layout.keys[i].key] = 1;
			inside = test_inside(&layout.keys[i].rect, width, height);
			if (layout.keys[i].rect.width < 48 ||
			    layout.keys[i].rect.height < 48 ||
			    inside == 0) {
				printf("%dx%d: key %d\n", width, height, (int)layout.keys[i].key);
				test_expect(0, "a Scientific key's size");
				return;
			}

			/* Against the ones before it. */
			for (j = 0; j < i; j++)
				test_expect(test_overlap(&layout.keys[i].rect, &layout.keys[j].rect) == 0, "Scientific keys apart");
		}
	}

	/* The narrow groups have the keys that change them, and no EXP. */
	for (key = CALC_KEY_NONE + 1; key < CALC_KEYS; key++) {
		if (groups == 1 && (key == CALC_KEY_FUNCTIONS || key == CALC_KEY_DIGITS))
			continue;

		/* Nor do the narrow groups have EXP. */
		if (groups == 2 && key == CALC_KEY_EXPONENT)
			continue;

		/* Every other key is in a group. */
		if (seen[key] == 0) {
			printf("%dx%d: no key %d\n", width, height, key);
			test_expect(0, "every key");
			return;
		}
	}
}

/* Tells whether a layout shows a key. */
static int
test_has(
	const struct calc_layout *layout,
	enum calc_key key)
{
	int i;

	/* Looks for the key. */
	for (i = 0; i < layout->key_count; i++) {
		if (layout->keys[i].key == key)
			return 1;
	}

	/* It does not. */
	return 0;
}

/* The arrow keys across the nine columns. */
static void
test_scientific_focus(void)
{
	static const struct calc_layout_wish wish = {0, 0, 1, 0};
	struct calc_keypad keypad;
	struct calc_layout layout;

	/* A wide layout to move the focus over. */
	calc_layout_make(&layout, 720, 540, 8, &wish);
	memset(&keypad, 0, sizeof(keypad));
	calc_keypad_focus_move(&keypad, &layout, 1, 0);
	test_expect(keypad.focus == CALC_KEY_INVERSE, "the first key");
	calc_keypad_focus_move(&keypad, &layout, 8, 0);
	test_expect(keypad.focus == CALC_KEY_DIVIDE, "to the last column");
	calc_keypad_focus_move(&keypad, &layout, 1, 0);
	test_expect(keypad.focus == CALC_KEY_DIVIDE, "no further");
	calc_keypad_focus_move(&keypad, &layout, 0, 1);
	test_expect(keypad.focus == CALC_KEY_MULTIPLY, "a row down");
	calc_keypad_focus_move(&keypad, &layout, -4, 0);
	test_expect(keypad.focus == CALC_KEY_LOG, "across the groups");
}

/* Each function key's items, with "inv" and after "=". */
static void
test_scientific_keys(void)
{
	static const struct {
		const char *before;
		enum calc_key key;
		int inverse;
		const char *expression;
	} rows[] = {
		{"", CALC_KEY_SIN, 0, "sin("}, {"", CALC_KEY_SIN, 1, "asin("}, {"", CALC_KEY_COS, 0, "cos("},
		{"", CALC_KEY_COS, 1, "acos("}, {"", CALC_KEY_TAN, 0, "tan("}, {"", CALC_KEY_TAN, 1, "atan("},
		{"", CALC_KEY_SINH, 0, "sinh("}, {"", CALC_KEY_SINH, 1, "asinh("}, {"", CALC_KEY_COSH, 0, "cosh("},
		{"", CALC_KEY_COSH, 1, "acosh("}, {"", CALC_KEY_TANH, 0, "tanh("}, {"", CALC_KEY_TANH, 1, "atanh("},
		{"", CALC_KEY_LN, 0, "ln("}, {"", CALC_KEY_LN, 1, "ln("}, {"", CALC_KEY_LOG, 1, "log("},
		{"", CALC_KEY_LOG2, 0, "log2("}, {"", CALC_KEY_ABSOLUTE, 1, "abs("}, {"", CALC_KEY_SQUARE_ROOT, 0, "sqrt("},
		{"", CALC_KEY_CUBE_ROOT, 1, "cbrt("}, {"", CALC_KEY_PI, 0, "p"}, {"", CALC_KEY_EULER, 0, "e"},
		{"5", CALC_KEY_FACTORIAL, 0, "5!"}, {"5", CALC_KEY_SQUARE, 0, "5s"}, {"5", CALC_KEY_CUBE, 0, "5^3"},
		{"5", CALC_KEY_RECIPROCAL, 0, "5^-1"}, {"5", CALC_KEY_POWER, 0, "5^"}, {"5", CALC_KEY_EXP, 0, "5e^("},
		{"", CALC_KEY_TEN, 0, "10^("}, {"5", CALC_KEY_TEN, 0, "5*10^("}, {"5+", CALC_KEY_TEN, 0, "5+10^("},
		{"8", CALC_KEY_ROOT, 0, "8r"}, {"5", CALC_KEY_EXPONENT, 0, "5E"}
	};
	enum calc_did did;
	size_t i;

	/* The key after what was typed, and one undo takes it back. */
	for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
		calc_engine_init(&test_engine);
		test_type(rows[i].before);
		did = calc_input_key(&test_engine, rows[i].key, rows[i].inverse);
		test_expect(did == CALC_DID_CHANGE, "a function key");
		test_written("function key", rows[i].expression);
		(void)calc_engine_undo(&test_engine);
		test_written("one undo", rows[i].before);
	}

	/* Keys after an answer. */
	test_after_answer(CALC_KEY_CUBE, CALC_DID_CHANGE, "[5e0]^3");
	test_after_answer(CALC_KEY_RECIPROCAL, CALC_DID_CHANGE, "[5e0]^-1");
	test_after_answer(CALC_KEY_EXP, CALC_DID_CHANGE, "e^(");
	test_after_answer(CALC_KEY_TEN, CALC_DID_CHANGE, "10^(");
	test_after_answer(CALC_KEY_SIN, CALC_DID_CHANGE, "sin(");
	test_after_answer(CALC_KEY_EXPONENT, CALC_DID_NOTHING, "2+3");

	/* The keys that change what shows enter nothing. */
	calc_engine_init(&test_engine);
	test_expect(calc_input_key(&test_engine, CALC_KEY_INVERSE, 0) == CALC_DID_NOTHING, "inv");
	test_expect(calc_input_key(&test_engine, CALC_KEY_UNIT, 0) == CALC_DID_NOTHING, "deg");
	test_expect(calc_input_key(&test_engine, CALC_KEY_FUNCTIONS, 0) == CALC_DID_NOTHING, "functions");
	test_expect(calc_input_key(&test_engine, CALC_KEY_DIGITS, 0) == CALC_DID_NOTHING, "digits");
}

/* A key pressed on the answer of 2+3. */
static void
test_after_answer(
	enum calc_key key,
	enum calc_did did,
	const char *expected)
{
	enum calc_did got;

	/* An answer to go on from. */
	calc_engine_init(&test_engine);
	test_type("2+3=");
	got = calc_input_key(&test_engine, key, 0);
	test_expect(got == did, "after =");
	test_written("after =", expected);
}

/* The names typed character by character, as Scientific takes them. */
static void
test_names_typed(void)
{
	static const struct {
		const char *typed;
		const char *expression;
	} rows[] = {
		{"s", "'s"}, {"si", "'s'i"}, {"sin", "'s'i'n"}, {"sin3", "sin(3"}, {"sin30", "sin(30"}, {"sin(3", "sin(3"},
		{"sinh1", "sinh(1"}, {"2pi+", "2p+"}, {"2pisin1", "2psin(1"}, {"pix2", "p*2"}, {"log2", "log2("},
		{"log21", "log2(1"}, {"log(2", "log(2"}, {"q", ""}, {"sz", "'s"}, {"2e3", "2e3"}, {"SIN3", "sin(3"},
		{"ans+", "'a'n's+"}
	};
	char text[64];
	size_t i;

	/* Each row types, then presses. */
	for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
		calc_engine_init(&test_engine);
		test_type(rows[i].typed);
		test_written(rows[i].typed, rows[i].expression);
	}

	/* An unfinished name is left unfinished. */
	calc_engine_init(&test_engine);
	test_type("si=");
	test_written("si=", "'s'i");
	test_expect(test_engine.answered == 0 && test_engine.failure == CALC_UNFINISHED, "Unfinished");
	(void)calc_input_key(&test_engine, CALC_KEY_DELETE, 0);
	test_written("Backspace", "'s");

	/* "ans" with no answer. */
	calc_engine_init(&test_engine);
	test_type("ans+=");
	test_expect(test_engine.answered == 0 && test_engine.failure == CALC_UNFINISHED, "ans with no answer");

	/* pi alone. */
	calc_engine_init(&test_engine);
	test_type("pi=");
	test_expect(test_engine.answered == 1, "pi answered");
	(void)number_to_text(&test_engine.answer, text, sizeof(text));
	test_expect(strncmp(text, "~3.14159265358979", 17) == 0, "pi");

	/* e as a factor: 2 e 3 is 6e. */
	calc_engine_init(&test_engine);
	test_type("2e3=");
	(void)number_to_text(&test_engine.answer, text, sizeof(text));
	test_expect(strncmp(text, "~1.630969097", 12) == 0, "2 times e times 3");

	/* "ans" after an answer. */
	calc_engine_init(&test_engine);
	test_type("2+3=7+ans=");
	test_written("ans", "7+[5e0]");

	/* A settled name and the key after it are two changes. */
	calc_engine_init(&test_engine);
	test_type("sin");
	test_expect(calc_input_key(&test_engine, CALC_KEY_3, 0) == CALC_DID_CHANGE, "a key settles");
	test_written("settled", "sin(3");

	/* Basic types no names; "x" is the times sign in both. */
	calc_engine_init(&test_engine);
	test_expect(calc_input_text(&test_engine, "s", 0) == CALC_DID_NOTHING, "no names in Basic");
	test_written("Basic", "");
	(void)calc_input_text(&test_engine, "2", 0);
	(void)calc_input_text(&test_engine, "x", 0);
	test_written("x", "2*");
}

/* Types ASCII characters one by one, as Scientific takes them. */
static void
test_type(
	const char *text)
{
	char one[2];
	size_t i;

	/* One character at a time. */
	one[1] = '\0';
	for (i = 0; text[i] != '\0'; i++) {
		one[0] = text[i];
		(void)calc_input_text(&test_engine, one, 1);
	}
}

/* Many random keys and characters; the letters left in place always begin a name. */
static void
test_random(void)
{
	static const char *const characters[] = {
		"0", "1", "2", "3", "9", ".", "+", "-", "*", "/", "x", "^", "(", ")", "%", "!", "=", " ",
		"a", "b", "c", "e", "g", "h", "i", "l", "n", "o", "p", "q", "r", "s", "t", "A", "P", "S"
	};
	unsigned long state;
	long step;
	int choice;
	int good;

	/* A walk of random inputs. */
	state = 17UL;
	calc_engine_init(&test_engine);
	for (step = 0; step < 200000L; step++) {
		state = state * 1103515245UL + 12345UL;
		choice = (int)((state >> 16) % 100UL);
		state = state * 1103515245UL + 12345UL;
		if (choice < 70) {
			choice = (int)((state >> 16) % (sizeof(characters) / sizeof(characters[0])));
			(void)calc_input_text(&test_engine, characters[choice], 1);
		} else if (choice < 96) {
			choice = (int)((state >> 16) % (unsigned long)CALC_KEYS);
			(void)calc_input_key(&test_engine, (enum calc_key)choice, (int)((state >> 8) & 1UL));
		} else if (choice < 98) {
			(void)calc_engine_undo(&test_engine);
		} else {
			(void)calc_input_key(&test_engine, CALC_KEY_CLEAR, 0);
		}

		/* Every run of letters begins a name, after every step. */
		good = test_letters_begin_names();
		if (good == 0) {
			printf("step %ld\n", step);
			test_expect(0, "letters that begin no name");
			return;
		}
	}
}

/* Tells whether every run of letters begins a name. */
static int
test_letters_begin_names(void)
{
	static const char *const names[] = {
		"sin", "cos", "tan", "asin", "acos", "atan", "sinh", "cosh", "tanh", "asinh", "acosh", "atanh",
		"ln", "log", "lb", "sqrt", "cbrt", "abs", "pi", "e", "ans"
	};
	const struct calc_expression *expression;
	char run[CALC_ITEMS_MAX + 1];
	int length;
	int i;
	size_t name;
	int found;
	int order;

	/* Each run of letters in turn. */
	expression = &test_engine.expression;
	length = 0;
	for (i = 0; i <= expression->count; i++) {
		if (i < expression->count && expression->items[i].kind == CALC_LETTER) {
			run[length] = (char)expression->items[i].detail;
			length++;
			continue;
		}

		/* There is no run between two other items. */
		if (length == 0)
			continue;

		/* The run is looked up and the next one begun. */
		run[length] = '\0';
		length = 0;
		found = 0;
		for (name = 0; name < sizeof(names) / sizeof(names[0]); name++) {
			order = strncmp(names[name], run, strlen(run));
			if (order == 0)
				found = 1;
		}

		/* A run that begins no name fails. */
		if (found == 0)
			return 0;
	}

	/* Every run begins one. */
	return 1;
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

	/* The key's middle. */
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

	/* Looks for the key. */
	for (i = 0; i < layout->key_count; i++) {
		if (layout->keys[i].key == key)
			return &layout->keys[i];
	}

	/* It is not there. */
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

	/* Presses at the key's middle. */
	test_center(layout, key, &x, &y);
	taken = calc_keypad_down(keypad, layout, id, x, y, now_us);

	/* Succeeded: whether it was taken. */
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

	/* Lifts at the key's middle. */
	test_center(layout, key, &x, &y);
	entered = calc_keypad_up(keypad, layout, id, x, y, &took);

	/* Succeeded: the key entered. */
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

	/* Nor where one is above the other. */
	if (first->y + first->height <= second->y || second->y + second->height <= first->y)
		return 0;

	/* Succeeded: they overlap. */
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

	/* Nor past the right or the bottom. */
	if (rect->x + rect->width > width || rect->y + rect->height > height)
		return 0;

	/* Succeeded: it is inside. */
	return 1;
}

/* Compares the calculator's expression. */
static void
test_written(
	const char *what,
	const char *expected)
{
	char text[CALC_TEXT_ROOM];
	int order;

	/* The expression as it is written. */
	calc_expression_write(&test_engine.expression, text, sizeof(text));
	order = strcmp(text, expected);
	if (order != 0) {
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

	/* Counts every failure, and prints the first. */
	test_failures++;
	if (test_failures <= TEST_PRINTED_MAX)
		printf("FAIL %s\n", what);
}
