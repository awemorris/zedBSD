/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the boot loader command line's typed line
 * (bootloader/common/ok-line.c) and of its rows of output
 * (bootloader/common/ok-screen.c), linked as they are built.
 *
 * Expected values are worked out by hand from the rules of the keys and of
 * the paging, not taken from what the code answers.
 *
 * tests/ok-line-host-test.sh builds and runs it.  The last line is "PASS"
 * or "FAIL".
 */

#include "bootloader/common/boot-override.h"
#include "bootloader/common/ok-line.h"
#include "bootloader/common/ok-screen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many random keys the line takes. */
#define RANDOM_KEYS 1000000L

/* A screen the test drives, and the rows it expects. */
struct grid {
	unsigned columns;
	unsigned rows;
};

/* How many checks failed. */
static int failures;

/* How many checks ran. */
static int checks;

/* The line and the screens, which are too large for a stack. */
static struct zbl_ok_line line;
static struct zbl_ok_screen screen;
static struct zbl_ok_screen other_screen;

static void expect(int condition, const char *what);
static enum zbl_ok_line_result press(enum zbl_menu_key_kind kind, char character, unsigned modifiers);
static enum zbl_ok_line_result named(enum zbl_menu_key_kind kind);
static enum zbl_ok_line_result control(char character);
static void type(const char *text);
static void expect_line(const char *text, size_t cursor, const char *what);
static void expect_cut(const char *text, const char *what);
static void enter_and_keep(const char *text);
static void fill(char *buffer, char character, size_t length);
static uint32_t random_next(uint32_t *state);
static void test_editing(void);
static void test_cutting(void);
static void test_bounds(void);
static void test_history(void);
static void test_random(void);
static void view_of(const struct zbl_ok_screen *shown, const char *head, const struct zbl_ok_line *typed, unsigned index, struct zbl_ok_view *view);
static void expect_row(unsigned index, const char *head, const struct zbl_ok_line *typed, const char *text, int cursor, const char *what);
static void lines_text(char *buffer, int first, int count);
static void test_rows(const struct grid *grid);
static void test_pages(const struct grid *grid);
static void test_pieces(const struct grid *grid);
static void test_feet(const struct grid *grid);
static void test_ring(const struct grid *grid);
static void test_keep(const struct grid *grid);
static void test_sizes(void);

/*
 * Runs every check and says whether all of them passed.
 */
int
main(void)
{
	static const struct grid wide = { 80U, 34U };
	static const struct grid narrow = { 53U, 18U };

	/* Checks the typed line. */
	test_editing();
	test_cutting();
	test_bounds();
	test_history();
	test_random();

	/* Checks the rows on both sizes of grid. */
	test_rows(&wide);
	test_rows(&narrow);
	test_pages(&wide);
	test_pages(&narrow);
	test_pieces(&wide);
	test_pieces(&narrow);
	test_feet(&wide);
	test_feet(&narrow);
	test_ring(&wide);
	test_ring(&narrow);
	test_keep(&wide);
	test_keep(&narrow);
	test_sizes();

	/* Reports the result. */
	printf("%d checks, %d failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");

	/* Succeeded: every check passed. */
	return 0;
}

/* Counts a check and prints it when it failed. */
static void
expect(
	int condition,
	const char *what)
{
	/* Counts the check. */
	checks++;

	/* Reports a failed one. */
	if (!condition) {
		failures++;
		printf("failed: %s\n", what);
	}
}

/* Sends one key to the line. */
static enum zbl_ok_line_result
press(
	enum zbl_menu_key_kind kind,
	char character,
	unsigned modifiers)
{
	struct zbl_menu_key key;
	enum zbl_ok_line_result result;

	/* Builds the key. */
	key.kind = kind;
	key.character = character;
	key.modifiers = modifiers;

	/* Hands it to the line. */
	result = zbl_ok_line_key(&line, &key);

	/* Succeeded: reports what the line did. */
	return result;
}

/* Sends a key with a name. */
static enum zbl_ok_line_result
named(
	enum zbl_menu_key_kind kind)
{
	enum zbl_ok_line_result result;

	/* Presses the key with nothing held. */
	result = press(kind, 0, 0U);

	/* Succeeded: reports what the line did. */
	return result;
}

/* Sends a letter with Control held. */
static enum zbl_ok_line_result
control(
	char character)
{
	enum zbl_ok_line_result result;

	/* Presses the letter with the Control bit. */
	result = press(ZBL_MENU_KEY_CHARACTER, character, ZBL_BOOT_OVERRIDE_KMSG);

	/* Succeeded: reports what the line did. */
	return result;
}

/* Types a text one key at a time. */
static void
type(
	const char *text)
{
	size_t index;

	/* Presses each character. */
	for (index = 0; text[index] != '\0'; index++)
		(void)press(ZBL_MENU_KEY_CHARACTER, text[index], 0U);
}

/* Checks the text and the cursor of the line. */
static void
expect_line(
	const char *text,
	size_t cursor,
	const char *what)
{
	int same;

	/* Compares the text. */
	same = strcmp(line.text, text);
	expect(same == 0, what);
	if (same != 0)
		printf("  line is \"%s\", expected \"%s\"\n", line.text, text);

	/* Compares the length and the cursor. */
	expect(line.length == strlen(text), what);
	expect(line.cursor == cursor, what);
	if (line.cursor != cursor)
		printf("  cursor is %zu, expected %zu\n", line.cursor, cursor);
}

/* Checks the cut text. */
static void
expect_cut(
	const char *text,
	const char *what)
{
	size_t length;
	int same;

	/* Compares the length and the bytes. */
	length = strlen(text);
	expect(line.cut_length == length, what);
	same = memcmp(line.cut, text, length);
	expect(same == 0, what);
}

/* Types a line, enters it and puts it into the history. */
static void
enter_and_keep(
	const char *text)
{
	/* Types and enters the line. */
	type(text);
	(void)named(ZBL_MENU_KEY_ENTER);
	zbl_ok_line_done(&line, 1);
}

/* Fills a buffer with one character and ends it. */
static void
fill(
	char *buffer,
	char character,
	size_t length)
{
	/* Writes the characters and the NUL. */
	memset(buffer, character, length);
	buffer[length] = '\0';
}

/* Gives the next number of a fixed pseudo random sequence. */
static uint32_t
random_next(
	uint32_t *state)
{
	/* A linear congruential step; the high bits are the useful ones. */
	*state = *state * 1103515245U + 12345U;

	/* Succeeded: the upper bits of the state. */
	return *state >> 8;
}

/* Checks the keys that move and delete. */
static void
test_editing(void)
{
	enum zbl_ok_line_result result;

	/* The worked example of cutting and putting back. */
	zbl_ok_line_init(&line);
	type("boot disk0:3");
	(void)control('a');
	(void)control('k');
	(void)control('y');
	(void)control('y');
	expect_line("boot disk0:3boot disk0:3", 24U, "example of ^A ^K ^Y ^Y");

	/* A character goes in at the cursor. */
	zbl_ok_line_init(&line);
	type("abd");
	(void)named(ZBL_MENU_KEY_LEFT);
	result = press(ZBL_MENU_KEY_CHARACTER, 'c', 0U);
	expect(result == ZBL_OK_LINE_CHANGED, "insert changes");
	expect_line("abcd", 3U, "insert in the middle");

	/* Backspace and Control-H delete before the cursor. */
	zbl_ok_line_init(&line);
	type("abc");
	(void)named(ZBL_MENU_KEY_BACKSPACE);
	expect_line("ab", 2U, "backspace");
	(void)control('h');
	expect_line("a", 1U, "control h");
	(void)named(ZBL_MENU_KEY_HOME);
	result = named(ZBL_MENU_KEY_BACKSPACE);
	expect(result == ZBL_OK_LINE_SAME, "backspace at the start is nothing");
	expect_line("a", 0U, "backspace at the start");

	/* Delete and Control-D delete at the cursor. */
	zbl_ok_line_init(&line);
	type("abc");
	(void)named(ZBL_MENU_KEY_HOME);
	(void)named(ZBL_MENU_KEY_DELETE);
	expect_line("bc", 0U, "delete");
	(void)control('d');
	expect_line("c", 0U, "control d");
	(void)named(ZBL_MENU_KEY_END);
	result = named(ZBL_MENU_KEY_DELETE);
	expect(result == ZBL_OK_LINE_SAME, "delete at the end is nothing");
	expect_line("c", 1U, "delete at the end");

	/* The arrows, Control-B and Control-F move by one and stop at the ends. */
	zbl_ok_line_init(&line);
	type("abc");
	(void)control('b');
	expect_line("abc", 2U, "control b");
	(void)named(ZBL_MENU_KEY_LEFT);
	expect_line("abc", 1U, "left");
	(void)control('f');
	expect_line("abc", 2U, "control f");
	(void)named(ZBL_MENU_KEY_RIGHT);
	expect_line("abc", 3U, "right");
	result = named(ZBL_MENU_KEY_RIGHT);
	expect(result == ZBL_OK_LINE_SAME, "right at the end is nothing");
	(void)named(ZBL_MENU_KEY_HOME);
	result = named(ZBL_MENU_KEY_LEFT);
	expect(result == ZBL_OK_LINE_SAME, "left at the start is nothing");
	expect_line("abc", 0U, "left at the start");

	/* Home, End, Control-A and Control-E go to the start and the end. */
	(void)control('e');
	expect_line("abc", 3U, "control e");
	(void)control('a');
	expect_line("abc", 0U, "control a");
	(void)named(ZBL_MENU_KEY_END);
	expect_line("abc", 3U, "end");
	result = named(ZBL_MENU_KEY_HOME);
	expect(result == ZBL_OK_LINE_CHANGED, "home moves");
	expect_line("abc", 0U, "home");

	/* A Control letter may come in either case. */
	(void)control('E');
	expect_line("abc", 3U, "control E upper case");
	(void)control('A');
	expect_line("abc", 0U, "control A upper case");

	/* Return and Escape leave the line as it is. */
	zbl_ok_line_init(&line);
	type("words");
	(void)named(ZBL_MENU_KEY_LEFT);
	result = named(ZBL_MENU_KEY_ENTER);
	expect(result == ZBL_OK_LINE_ENTERED, "return");
	expect_line("words", 4U, "return keeps the line");
	result = named(ZBL_MENU_KEY_ESCAPE);
	expect(result == ZBL_OK_LINE_ESCAPED, "escape");
	expect_line("words", 4U, "escape keeps the line");

	/* Alt characters, other Control characters and other keys do nothing. */
	result = press(ZBL_MENU_KEY_CHARACTER, 'x', ZBL_BOOT_OVERRIDE_ALT);
	expect(result == ZBL_OK_LINE_SAME, "alt character");
	result = press(ZBL_MENU_KEY_CHARACTER, 'a', ZBL_BOOT_OVERRIDE_ALT | ZBL_BOOT_OVERRIDE_KMSG);
	expect(result == ZBL_OK_LINE_SAME, "alt control character");
	result = control('q');
	expect(result == ZBL_OK_LINE_SAME, "control q");
	result = control('1');
	expect(result == ZBL_OK_LINE_SAME, "control digit");
	result = named(ZBL_MENU_KEY_PAGE_UP);
	expect(result == ZBL_OK_LINE_SAME, "page up");
	result = named(ZBL_MENU_KEY_PAGE_DOWN);
	expect(result == ZBL_OK_LINE_SAME, "page down");
	result = named(ZBL_MENU_KEY_OTHER);
	expect(result == ZBL_OK_LINE_SAME, "other key");
	result = named(ZBL_MENU_KEY_NONE);
	expect(result == ZBL_OK_LINE_SAME, "no key");
	expect_line("words", 4U, "keys that do nothing");

	/* Shift does not change what a character does. */
	(void)press(ZBL_MENU_KEY_CHARACTER, 'S', ZBL_BOOT_OVERRIDE_LOGIN);
	expect_line("wordSs", 5U, "shift character");

	/* Characters outside space to tilde are not typed. */
	zbl_ok_line_init(&line);
	result = press(ZBL_MENU_KEY_CHARACTER, 0x1f, 0U);
	expect(result == ZBL_OK_LINE_SAME, "0x1f");
	result = press(ZBL_MENU_KEY_CHARACTER, 0x7f, 0U);
	expect(result == ZBL_OK_LINE_SAME, "0x7f");
	result = press(ZBL_MENU_KEY_CHARACTER, (char)-61, 0U);
	expect(result == ZBL_OK_LINE_SAME, "high byte");
	(void)press(ZBL_MENU_KEY_CHARACTER, ' ', 0U);
	(void)press(ZBL_MENU_KEY_CHARACTER, '~', 0U);
	expect_line(" ~", 2U, "space and tilde");
}

/* Checks the keys that cut and put. */
static void
test_cutting(void)
{
	enum zbl_ok_line_result result;

	/* Control-U cuts the whole line, wherever the cursor is. */
	zbl_ok_line_init(&line);
	type("abc def");
	(void)control('b');
	(void)control('b');
	result = control('u');
	expect(result == ZBL_OK_LINE_CHANGED, "control u changes");
	expect_line("", 0U, "control u");
	expect_cut("abc def", "control u cut");
	(void)control('y');
	expect_line("abc def", 7U, "control y after control u");

	/* Cutting nothing keeps the text cut before. */
	(void)control('u');
	result = control('u');
	expect(result == ZBL_OK_LINE_SAME, "control u on an empty line");
	expect_cut("abc def", "control u on an empty line keeps the cut");

	/* Control-K cuts from the cursor to the end. */
	zbl_ok_line_init(&line);
	type("hello world");
	(void)named(ZBL_MENU_KEY_HOME);
	(void)named(ZBL_MENU_KEY_RIGHT);
	(void)named(ZBL_MENU_KEY_RIGHT);
	(void)named(ZBL_MENU_KEY_RIGHT);
	(void)named(ZBL_MENU_KEY_RIGHT);
	(void)named(ZBL_MENU_KEY_RIGHT);
	(void)control('k');
	expect_line("hello", 5U, "control k");
	expect_cut(" world", "control k cut");
	result = control('k');
	expect(result == ZBL_OK_LINE_SAME, "control k at the end");
	expect_cut(" world", "control k at the end keeps the cut");

	/* Control-W cuts the blanks before the cursor and the word before them. */
	zbl_ok_line_init(&line);
	type("one two  ");
	(void)control('w');
	expect_line("one ", 4U, "control w with blanks");
	expect_cut("two  ", "control w cut with blanks");
	(void)control('w');
	expect_line("", 0U, "control w on the last word");
	expect_cut("one ", "control w cut of the last word");
	result = control('w');
	expect(result == ZBL_OK_LINE_SAME, "control w at the start");

	/* Control-W with the cursor inside a word. */
	zbl_ok_line_init(&line);
	type("abc def");
	(void)named(ZBL_MENU_KEY_LEFT);
	(void)control('w');
	expect_line("abc f", 4U, "control w inside a word");
	expect_cut("de", "control w inside a word cut");

	/* Control-W on blanks only. */
	zbl_ok_line_init(&line);
	type("   ");
	(void)control('w');
	expect_line("", 0U, "control w on blanks");
	expect_cut("   ", "control w on blanks cut");

	/* Control-Y with nothing cut does nothing, and puts in at the cursor. */
	zbl_ok_line_init(&line);
	result = control('y');
	expect(result == ZBL_OK_LINE_SAME, "control y with nothing cut");
	type("ac");
	(void)named(ZBL_MENU_KEY_LEFT);
	zbl_ok_line_cut_set(&line, "b", 1U);
	(void)control('y');
	expect_line("abc", 2U, "control y in the middle");

	/* A text given from outside replaces the cut text. */
	zbl_ok_line_init(&line);
	zbl_ok_line_cut_set(&line, "/pci@0/disk", 11U);
	(void)control('y');
	expect_line("/pci@0/disk", 11U, "cut set and control y");
}

/* Checks the longest line. */
static void
test_bounds(void)
{
	char full[ZBL_OK_LINE_MAX + 1U];
	char longer[400];
	char expected[ZBL_OK_LINE_MAX + 1U];
	enum zbl_ok_line_result result;

	/* 255 characters are taken and the next one is not. */
	zbl_ok_line_init(&line);
	fill(full, 'a', 255U);
	type(full);
	expect_line(full, 255U, "255 characters");
	result = press(ZBL_MENU_KEY_CHARACTER, 'b', 0U);
	expect(result == ZBL_OK_LINE_SAME, "the 256th character");
	expect_line(full, 255U, "the 256th character is dropped");

	/* Control-Y puts in what fits. */
	zbl_ok_line_init(&line);
	fill(full, 'a', 250U);
	type(full);
	zbl_ok_line_cut_set(&line, "0123456789", 10U);
	(void)control('y');
	fill(expected, 'a', 250U);
	memcpy(expected + 250, "01234", 6U);
	expect_line(expected, 255U, "control y up to 255");

	/* What does not fit is left out when the cursor is in the middle too. */
	zbl_ok_line_init(&line);
	fill(full, 'a', 253U);
	type(full);
	(void)named(ZBL_MENU_KEY_HOME);
	zbl_ok_line_cut_set(&line, "XYZW", 4U);
	(void)control('y');
	expected[0] = 'X';
	expected[1] = 'Y';
	fill(expected + 2, 'a', 253U);
	expect_line(expected, 2U, "control y at the start of a long line");

	/* A long text given from outside is cut to 255 bytes. */
	zbl_ok_line_init(&line);
	fill(longer, 'z', 399U);
	zbl_ok_line_cut_set(&line, longer, 399U);
	expect(line.cut_length == 255U, "cut set is cut to the room");
	(void)control('y');
	expect(line.length == 255U, "control y of a long text");
}

/* Checks the lines typed before. */
static void
test_history(void)
{
	enum zbl_ok_line_result result;
	int index;
	char name[8];

	/* With no line kept, up and down do nothing. */
	zbl_ok_line_init(&line);
	result = named(ZBL_MENU_KEY_UP);
	expect(result == ZBL_OK_LINE_SAME, "up with no history");
	result = named(ZBL_MENU_KEY_DOWN);
	expect(result == ZBL_OK_LINE_SAME, "down with no history");

	/* Nine lines leave the last eight. */
	for (index = 1; index <= 9; index++) {
		sprintf(name, "l%d", index);
		enter_and_keep(name);
	}
	expect(line.history_count == 8U, "eight lines are kept");
	(void)named(ZBL_MENU_KEY_UP);
	expect_line("l9", 2U, "up to the newest");
	for (index = 8; index >= 2; index--) {
		(void)control('p');
		sprintf(name, "l%d", index);
		expect_line(name, 2U, "control p goes older");
	}
	result = named(ZBL_MENU_KEY_UP);
	expect(result == ZBL_OK_LINE_SAME, "up at the oldest");
	expect_line("l2", 2U, "the oldest is l2");
	(void)control('n');
	expect_line("l3", 2U, "control n goes newer");

	/* A line of the user's own is kept while older ones are shown. */
	zbl_ok_line_init(&line);
	enter_and_keep("l8");
	enter_and_keep("l9");
	type("dra");
	(void)named(ZBL_MENU_KEY_LEFT);
	(void)named(ZBL_MENU_KEY_LEFT);
	(void)named(ZBL_MENU_KEY_UP);
	expect_line("l9", 2U, "up puts the cursor at the end");
	(void)control('p');
	expect_line("l8", 2U, "older");
	(void)named(ZBL_MENU_KEY_DOWN);
	expect_line("l9", 2U, "newer");
	(void)control('n');
	expect_line("dra", 3U, "back to the typed line");
	result = named(ZBL_MENU_KEY_DOWN);
	expect(result == ZBL_OK_LINE_SAME, "down on the typed line");
	expect_line("dra", 3U, "down on the typed line keeps it");

	/* Editing a line of the history does not change the history. */
	zbl_ok_line_init(&line);
	enter_and_keep("l8");
	enter_and_keep("l9");
	(void)named(ZBL_MENU_KEY_UP);
	type("x");
	expect_line("l9x", 3U, "an edited older line");
	result = named(ZBL_MENU_KEY_ENTER);
	expect(result == ZBL_OK_LINE_ENTERED, "enter an edited older line");
	expect_line("l9x", 3U, "the entered line");
	zbl_ok_line_done(&line, 1);
	expect_line("", 0U, "done empties the line");
	expect(line.history_count == 3U, "the edited line is added");
	(void)named(ZBL_MENU_KEY_UP);
	expect_line("l9x", 3U, "the edited line is newest");
	(void)named(ZBL_MENU_KEY_UP);
	expect_line("l9", 2U, "the original is unchanged");

	/* Blank lines and a repeat of the newest are not kept, nor a line not remembered. */
	zbl_ok_line_init(&line);
	enter_and_keep("one");
	enter_and_keep("two");
	enter_and_keep("");
	enter_and_keep("   ");
	expect(line.history_count == 2U, "blank lines are not kept");
	enter_and_keep("two");
	expect(line.history_count == 2U, "a repeat of the newest is not kept");
	enter_and_keep("one");
	expect(line.history_count == 3U, "a repeat of an older one is kept");
	type("secret");
	zbl_ok_line_done(&line, 0);
	expect(line.history_count == 3U, "a line not remembered");
	expect_line("", 0U, "done empties a line not remembered");

	/* The cut text stays over done. */
	zbl_ok_line_init(&line);
	type("abc");
	(void)control('u');
	zbl_ok_line_done(&line, 1);
	(void)control('y');
	expect_line("abc", 3U, "the cut text stays");

	/* Leaving a history line for a new one starts again at the typed line. */
	zbl_ok_line_init(&line);
	enter_and_keep("one");
	(void)named(ZBL_MENU_KEY_UP);
	zbl_ok_line_done(&line, 0);
	result = named(ZBL_MENU_KEY_DOWN);
	expect(result == ZBL_OK_LINE_SAME, "done comes back to the typed line");
	expect_line("", 0U, "done comes back to an empty line");
}

/* Sends random keys and checks that the line stays in bounds. */
static void
test_random(void)
{
	static const char text[] = "abcdefgh 0123/:,.-_?";
	struct zbl_menu_key key;
	uint32_t state;
	uint32_t value;
	long count;
	int sound;

	/* Starts from a fixed seed. */
	state = 1U;
	zbl_ok_line_init(&line);

	/* Sends one key after another. */
	sound = 1;
	for (count = 0; count < RANDOM_KEYS; count++) {
		value = random_next(&state);

		/* Most keys are characters, so that the line grows long. */
		key.kind = (enum zbl_menu_key_kind)(value % 15U);
		if ((value & 0x300U) != 0U)
			key.kind = ZBL_MENU_KEY_CHARACTER;

		/* Picks a letter, a printable byte or any byte. */
		value = random_next(&state);
		key.character = text[value % (sizeof(text) - 1U)];
		if ((value & 0x1f00U) == 0U)
			key.character = (char)(value & 0xffU);

		/* Holds a key down now and then. */
		value = random_next(&state);
		key.modifiers = 0U;
		if ((value & 7U) == 0U)
			key.modifiers = (value >> 3) & 7U;

		(void)zbl_ok_line_key(&line, &key);

		/* Enters the line or gives it a new cut text now and then. */
		value = random_next(&state);
		if ((value % 97U) == 0U)
			zbl_ok_line_done(&line, (int)(value & 1U));
		if ((value % 89U) == 0U)
			zbl_ok_line_cut_set(&line, text, value % (sizeof(text) - 1U));

		/* The cursor is inside the line, the line inside its room. */
		if (line.cursor > line.length ||
		    line.length > ZBL_OK_LINE_MAX ||
		    line.text[line.length] != '\0' ||
		    line.back > line.history_count ||
		    line.history_count > ZBL_OK_HISTORY_MAX ||
		    line.cut_length > ZBL_OK_LINE_MAX) {
			sound = 0;
			break;
		}
		if (strlen(line.text) != line.length) {
			sound = 0;
			break;
		}
	}
	expect(sound, "a million random keys keep the line sound");
}

/* Fetches one seen row. */
static void
view_of(
	const struct zbl_ok_screen *shown,
	const char *head,
	const struct zbl_ok_line *typed,
	unsigned index,
	struct zbl_ok_view *view)
{
	/* Fills the view from a filled memory, so that a field left out shows. */
	memset(view, 0x5a, sizeof(*view));
	zbl_ok_screen_view(shown, head, typed, index, view);
}

/* Checks the text and the cursor of one seen row of the screen. */
static void
expect_row(
	unsigned index,
	const char *head,
	const struct zbl_ok_line *typed,
	const char *text,
	int cursor,
	const char *what)
{
	struct zbl_ok_view view;
	int same;

	/* Reads the row. */
	view_of(&screen, head, typed, index, &view);

	/* Compares the text, its length and the cursor. */
	same = strcmp(view.text, text);
	expect(same == 0, what);
	if (same != 0)
		printf("  row %u is \"%s\", expected \"%s\"\n", index, view.text, text);
	expect(view.length == strlen(text), what);
	expect(view.cursor == cursor, what);
	if (view.cursor != cursor)
		printf("  row %u cursor %d, expected %d (%s)\n", index, view.cursor, cursor, what);
}

/* Writes the lines "line NNN" from a number on, each ended by a newline. */
static void
lines_text(
	char *buffer,
	int first,
	int count)
{
	int index;
	size_t length;

	/* Appends one line after another; each is 9 bytes. */
	length = 0;
	for (index = 0; index < count; index++) {
		sprintf(buffer + length, "line %03d\n", first + index);
		length += 9U;
	}
	buffer[length] = '\0';
}

/* Checks how text folds into rows. */
static void
test_rows(
	const struct grid *grid)
{
	char text[2 * ZBL_OK_COLUMNS_MAX + 4];
	char full[ZBL_OK_COLUMNS_MAX + 1U];
	struct zbl_ok_view view;
	size_t taken;
	unsigned columns;

	columns = grid->columns;
	fill(full, 'w', columns);

	/* A row of exactly the width and a newline is one row. */
	zbl_ok_screen_init(&screen, columns, grid->rows);
	fill(text, 'w', columns);
	strcat(text, "\n");
	taken = zbl_ok_screen_write(&screen, text, columns + 1U);
	expect(taken == columns + 1U, "a full row is taken");
	expect(screen.count == 1U, "a full row and a newline is one row");
	expect_row(0U, NULL, NULL, full, -1, "the full row");
	expect_row(1U, NULL, NULL, "", 0, "the cursor after the full row");

	/* The character after the width folds. */
	zbl_ok_screen_init(&screen, columns, grid->rows);
	fill(text, 'w', columns + 1U);
	(void)zbl_ok_screen_write(&screen, text, columns + 1U);
	expect(screen.count == 2U, "one more character is a second row");
	expect_row(1U, NULL, NULL, "w", 1, "the folded character");

	/* A newline alone is an empty row. */
	zbl_ok_screen_init(&screen, columns, grid->rows);
	(void)zbl_ok_screen_write(&screen, "\n", 1U);
	expect(screen.count == 1U, "a newline is a row");
	expect_row(0U, NULL, NULL, "", -1, "the empty row");
	expect_row(1U, NULL, NULL, "", 0, "the cursor after the empty row");

	/* Text that is not ended stays open and the next text goes on in it. */
	zbl_ok_screen_init(&screen, columns, grid->rows);
	(void)zbl_ok_screen_write(&screen, "abc", 3U);
	expect_row(0U, NULL, NULL, "abc", 3, "a row that is open");
	(void)zbl_ok_screen_write(&screen, "def", 3U);
	expect(screen.count == 1U, "the text goes on in the open row");
	expect_row(0U, NULL, NULL, "abcdef", 6, "the open row goes on");

	/* A full open row puts the cursor at the start of the next one. */
	zbl_ok_screen_init(&screen, columns, grid->rows);
	(void)zbl_ok_screen_write(&screen, full, columns);
	expect_row(0U, NULL, NULL, full, -1, "a full open row");
	expect_row(1U, NULL, NULL, "", 0, "the cursor after a full open row");

	/* Ending an open row makes the next text start a new one. */
	zbl_ok_screen_init(&screen, columns, grid->rows);
	(void)zbl_ok_screen_write(&screen, "abc", 3U);
	zbl_ok_screen_fresh(&screen);
	(void)zbl_ok_screen_write(&screen, "d", 1U);
	expect(screen.count == 2U, "fresh ends the row");
	expect_row(0U, NULL, NULL, "abc", -1, "the ended row");
	expect_row(1U, NULL, NULL, "d", 1, "the new row");

	/* A view outside the screen and of an empty screen. */
	zbl_ok_screen_init(&screen, columns, grid->rows);
	expect_row(0U, NULL, NULL, "", 0, "the cursor of an empty screen");
	expect_row(1U, NULL, NULL, "", -1, "below the cursor");
	view_of(&screen, NULL, NULL, grid->rows, &view);
	expect(view.length == 0U, "a row outside the screen is empty");
	expect(view.cursor == -1, "a row outside the screen has no cursor");
	expect(view.mark == ZBL_OK_NO_MARK, "a row outside the screen has no mark");
}

/* Checks the pause at the end of a page. */
static void
test_pages(
	const struct grid *grid)
{
	static char text[40 * 9 + 1];
	char full[ZBL_OK_COLUMNS_MAX + 1U];
	size_t taken;
	size_t total;
	size_t page;
	unsigned index;
	int paused;

	lines_text(text, 0, 40);
	total = strlen(text);
	page = (size_t)(grid->rows - 1U) * 9U;

	/* A page takes the rows but one, and the output waits. */
	zbl_ok_screen_init(&screen, grid->columns, grid->rows);
	taken = zbl_ok_screen_write(&screen, text, total);
	expect(taken == page, "a page takes rows - 1 lines");
	paused = zbl_ok_screen_paused(&screen);
	expect(paused == 1, "the output waits");
	taken = zbl_ok_screen_write(&screen, text + page, total - page);
	expect(taken == 0U, "a waiting screen takes nothing");

	/* A page more takes the rest, up to another page. */
	zbl_ok_screen_page(&screen);
	paused = zbl_ok_screen_paused(&screen);
	expect(paused == 0, "a page goes on");
	taken = zbl_ok_screen_write(&screen, text + page, total - page);
	if (grid->rows == 34U) {
		expect(taken == 7U * 9U, "the seven lines left");
		paused = zbl_ok_screen_paused(&screen);
		expect(paused == 0, "the rest does not fill a page");
	} else {
		expect(taken == page, "a second page of 17 lines");
		zbl_ok_screen_page(&screen);
		taken = zbl_ok_screen_write(&screen, text + 2U * page, total - 2U * page);
		expect(taken == 6U * 9U, "the six lines left");
	}

	/* One row more takes one line only. */
	zbl_ok_screen_init(&screen, grid->columns, grid->rows);
	(void)zbl_ok_screen_write(&screen, text, total);
	zbl_ok_screen_row_more(&screen);
	paused = zbl_ok_screen_paused(&screen);
	expect(paused == 0, "a row goes on");
	taken = zbl_ok_screen_write(&screen, text + page, total - page);
	expect(taken == 9U, "one more line");
	paused = zbl_ok_screen_paused(&screen);
	expect(paused == 1, "and it waits again");

	/* The newline that ends the last row of a page is taken. */
	zbl_ok_screen_init(&screen, grid->columns, grid->rows);
	for (index = 0; index < grid->rows - 2U; index++)
		(void)zbl_ok_screen_write(&screen, "x\n", 2U);
	(void)zbl_ok_screen_write(&screen, "last", 4U);
	taken = zbl_ok_screen_write(&screen, "\n", 1U);
	expect(taken == 1U, "the newline ends the last row");
	paused = zbl_ok_screen_paused(&screen);
	expect(paused == 0, "ending a row does not wait");
	taken = zbl_ok_screen_write(&screen, "y", 1U);
	expect(taken == 0U, "the next row waits");

	/* A newline that would start a row waits too. */
	zbl_ok_screen_page(&screen);
	for (index = 0; index < grid->rows - 1U; index++)
		(void)zbl_ok_screen_write(&screen, "x\n", 2U);
	taken = zbl_ok_screen_write(&screen, "\n", 1U);
	expect(taken == 0U, "an empty row is a row of the page");

	/* Rows folded without a newline count as rows. */
	zbl_ok_screen_init(&screen, grid->columns, grid->rows);
	fill(full, 'w', grid->columns);
	for (index = 0; index < grid->rows - 1U; index++) {
		taken = zbl_ok_screen_write(&screen, full, grid->columns);
		expect(taken == grid->columns, "a folded row is taken");
	}
	paused = zbl_ok_screen_paused(&screen);
	expect(paused == 0, "the last row of the page is open");
	taken = zbl_ok_screen_write(&screen, "w", 1U);
	expect(taken == 0U, "the folded row after the page waits");

	/* Rows added whole are not counted in the page. */
	zbl_ok_screen_init(&screen, grid->columns, grid->rows);
	for (index = 0; index < 10U; index++)
		zbl_ok_screen_row_add(&screen, "logo", (int)(index % 5U) - 1);
	taken = zbl_ok_screen_write(&screen, text, total);
	expect(taken == page, "whole rows are not counted");
}

/* Checks that the output one byte at a time looks like the output at once. */
static void
test_pieces(
	const struct grid *grid)
{
	static char text[40 * 9 + 1];
	struct zbl_ok_view first;
	struct zbl_ok_view second;
	size_t total;
	size_t done;
	size_t other_done;
	size_t taken;
	unsigned index;
	int paused;
	int same;
	int other_same;

	lines_text(text, 0, 40);
	total = strlen(text);
	zbl_ok_screen_init(&screen, grid->columns, grid->rows);
	zbl_ok_screen_init(&other_screen, grid->columns, grid->rows);
	done = 0;
	other_done = 0;
	same = 1;

	/* Writes a piece at a time to one screen and all to the other. */
	while (done < total || other_done < total) {
		/* Gives the first screen all there is left. */
		taken = zbl_ok_screen_write(&screen, text + done, total - done);
		done += taken;

		/* Gives the second screen one byte at a time until it waits. */
		while (other_done < total) {
			taken = zbl_ok_screen_write(&other_screen, text + other_done, 1U);
			if (taken == 0U)
				break;
			other_done += taken;
		}

		/* The two have taken the same and look the same. */
		if (done != other_done) {
			same = 0;
			break;
		}
		paused = zbl_ok_screen_paused(&screen);
		other_same = zbl_ok_screen_paused(&other_screen);
		if (paused != other_same)
			same = 0;
		for (index = 0; index < grid->rows; index++) {
			view_of(&screen, NULL, NULL, index, &first);
			view_of(&other_screen, NULL, NULL, index, &second);
			other_same = strcmp(first.text, second.text);
			if (other_same != 0 || first.cursor != second.cursor)
				same = 0;
		}

		zbl_ok_screen_page(&screen);
		zbl_ok_screen_page(&other_screen);
	}
	expect(same, "one byte at a time looks the same");
	expect(done == total, "all of the text was taken");
}

/* Checks the foot under the output. */
static void
test_feet(
	const struct grid *grid)
{
	char typed[ZBL_OK_LINE_MAX + 1U];
	char expected[ZBL_OK_COLUMNS_MAX + 1U];
	struct zbl_ok_view view;
	unsigned columns;
	unsigned index;
	unsigned rows;

	columns = grid->columns;
	rows = grid->rows;

	/* A short foot on an empty screen is the first row. */
	zbl_ok_screen_init(&screen, columns, rows);
	zbl_ok_line_init(&line);
	type("abc");
	expect_row(0U, "ok ", &line, "ok abc", 6, "a short foot");
	expect_row(1U, "ok ", &line, "", -1, "below a short foot");
	(void)named(ZBL_MENU_KEY_HOME);
	(void)named(ZBL_MENU_KEY_RIGHT);
	expect_row(0U, "ok ", &line, "ok abc", 4, "the cursor in the foot");

	/* A foot of exactly the width puts the cursor on the next row. */
	zbl_ok_line_init(&line);
	fill(typed, 'a', columns - 3U);
	type(typed);
	sprintf(expected, "ok %s", typed);
	expect_row(0U, "ok ", &line, expected, -1, "a foot of the width");
	expect_row(1U, "ok ", &line, "", 0, "the cursor after a full foot");

	/* A foot of two rows. */
	zbl_ok_line_init(&line);
	fill(typed, 'b', columns + 7U);
	type(typed);
	memcpy(expected, "ok ", 3U);
	fill(expected + 3, 'b', columns - 3U);
	expect_row(0U, "ok ", &line, expected, -1, "the first row of a long foot");
	fill(expected, 'b', 10U);
	expect_row(1U, "ok ", &line, expected, 10, "the second row of a long foot");

	/* A head alone, as for the question at the end of a page. */
	zbl_ok_screen_init(&screen, columns, rows);
	expect_row(0U, "More [<space>,<cr>,q] ?", NULL, "More [<space>,<cr>,q] ?", 23, "the question");

	/* The foot starts a new row after an open one. */
	zbl_ok_screen_init(&screen, columns, rows);
	(void)zbl_ok_screen_write(&screen, "abc", 3U);
	zbl_ok_line_init(&line);
	expect_row(0U, "ok ", &line, "abc", -1, "the open row above the foot");
	expect_row(1U, "ok ", &line, "ok ", 3, "the foot after the open row");

	/* The output and the foot longer than the screen show the last rows. */
	zbl_ok_screen_init(&screen, columns, rows);
	for (index = 0; index < 40U; index++) {
		sprintf(expected, "r%02u", index);
		zbl_ok_screen_row_add(&screen, expected, ZBL_OK_NO_MARK);
	}
	zbl_ok_line_init(&line);
	for (index = 0; index < rows - 1U; index++) {
		sprintf(expected, "r%02u", 40U + 1U - rows + index);
		expect_row(index, "ok ", &line, expected, -1, "the last rows of the output");
	}
	expect_row(rows - 1U, "ok ", &line, "ok ", 3, "the foot at the bottom");

	/* Rows with a mark keep it, rows written have none. */
	zbl_ok_screen_init(&screen, columns, rows);
	zbl_ok_screen_row_add(&screen, "logo a", -1);
	zbl_ok_screen_row_add(&screen, "logo b", 3);
	(void)zbl_ok_screen_write(&screen, "text\n", 5U);
	view_of(&screen, NULL, NULL, 0U, &view);
	expect(view.mark == -1, "the mark of the first row");
	view_of(&screen, NULL, NULL, 1U, &view);
	expect(view.mark == 3, "the mark of the second row");
	view_of(&screen, NULL, NULL, 2U, &view);
	expect(view.mark == ZBL_OK_NO_MARK, "a written row has no mark");

	/* A foot on a screen narrower than the line: 20 by 5 shows the last five rows of it. */
	zbl_ok_screen_init(&screen, 20U, 5U);
	zbl_ok_line_init(&line);
	fill(typed, 'c', 255U);
	type(typed);
	for (index = 0; index < 4U; index++)
		expect_row(index, "ok ", &line, "cccccccccccccccccccc", -1, "a long line, full rows");
	expect_row(4U, "ok ", &line, "cccccccccccccccccc", 18, "a long line, its last row");

	/* With the cursor at the start the row that holds it is not seen. */
	(void)named(ZBL_MENU_KEY_HOME);
	for (index = 0; index < 5U; index++) {
		view_of(&screen, "ok ", &line, index, &view);
		expect(view.cursor == -1, "the cursor above the screen");
	}
}

/* Checks the ring of kept rows. */
static void
test_ring(
	const struct grid *grid)
{
	static char text[9 + 1];
	size_t done;
	size_t taken;
	char expected[16];
	unsigned index;

	/* Writes 130 lines, going on by a page whenever the output waits. */
	zbl_ok_screen_init(&screen, grid->columns, grid->rows);
	for (index = 0; index < 130U; index++) {
		lines_text(text, (int)index, 1);
		done = 0;
		while (done < 9U) {
			taken = zbl_ok_screen_write(&screen, text + done, 9U - done);
			done += taken;
			if (done < 9U)
				zbl_ok_screen_page(&screen);
		}
	}

	/* The oldest row kept is the 67th, and 64 are kept. */
	expect(screen.count == 64U, "64 rows are kept");
	expect(strcmp(screen.kept[screen.first].text, "line 066") == 0, "the oldest row kept");

	/* The top row seen is line 131 - rows: the screen ends with the cursor row. */
	sprintf(expected, "line %03u", 131U - grid->rows);
	expect_row(0U, NULL, NULL, expected, -1, "the top row after 130 lines");
	expect_row(grid->rows - 2U, NULL, NULL, "line 129", -1, "the last line");
	expect_row(grid->rows - 1U, NULL, NULL, "", 0, "the cursor row");
}

/* Checks the foot becoming output. */
static void
test_keep(
	const struct grid *grid)
{
	static char text[40 * 9 + 1];
	char typed[ZBL_OK_LINE_MAX + 1U];
	char expected[ZBL_OK_COLUMNS_MAX + 1U];
	size_t total;
	size_t taken;
	size_t page;
	int paused;

	lines_text(text, 0, 40);
	total = strlen(text);
	page = (size_t)(grid->rows - 1U) * 9U;

	/* The open row is ended and the foot is a row of its own. */
	zbl_ok_screen_init(&screen, grid->columns, grid->rows);
	(void)zbl_ok_screen_write(&screen, "abc", 3U);
	zbl_ok_line_init(&line);
	type("boot");
	zbl_ok_screen_keep(&screen, "ok ", &line);
	expect(screen.count == 2U, "keep adds one row");
	expect_row(0U, NULL, NULL, "abc", -1, "the row before the kept foot");
	expect_row(1U, NULL, NULL, "ok boot", -1, "the kept foot");
	expect_row(2U, NULL, NULL, "", 0, "the cursor after the kept foot");

	/* A foot of exactly the width makes no empty row. */
	zbl_ok_screen_init(&screen, grid->columns, grid->rows);
	zbl_ok_line_init(&line);
	fill(typed, 'a', grid->columns - 3U);
	type(typed);
	zbl_ok_screen_keep(&screen, "ok ", &line);
	expect(screen.count == 1U, "a foot of the width is one row");
	sprintf(expected, "ok %s", typed);
	expect_row(0U, NULL, NULL, expected, -1, "the kept row");

	/* A longer foot folds. */
	zbl_ok_screen_init(&screen, grid->columns, grid->rows);
	zbl_ok_line_init(&line);
	fill(typed, 'a', grid->columns);
	type(typed);
	zbl_ok_screen_keep(&screen, "ok ", &line);
	expect(screen.count == 2U, "a longer foot is two rows");
	expect_row(1U, NULL, NULL, "aaa", -1, "the second kept row");

	/* An empty foot is one empty row, a head alone is a row of the head. */
	zbl_ok_screen_init(&screen, grid->columns, grid->rows);
	zbl_ok_screen_keep(&screen, "", NULL);
	expect(screen.count == 1U, "an empty foot is a row");
	expect_row(0U, NULL, NULL, "", -1, "the empty kept row");
	zbl_ok_screen_keep(&screen, "ok ", NULL);
	expect_row(1U, NULL, NULL, "ok ", -1, "a head alone");

	/* Keeping the foot starts a new page. */
	zbl_ok_screen_init(&screen, grid->columns, grid->rows);
	(void)zbl_ok_screen_write(&screen, text, total);
	zbl_ok_screen_keep(&screen, "ok ", NULL);
	paused = zbl_ok_screen_paused(&screen);
	expect(paused == 0, "keep ends the wait");
	taken = zbl_ok_screen_write(&screen, text, total);
	expect(taken == page, "a full page again after keep");
}

/* Checks the sizes of the grid and of the whole rows. */
static void
test_sizes(void)
{
	char longer[100];
	struct zbl_ok_view view;

	/* A size outside the range is moved into it. */
	zbl_ok_screen_init(&screen, 10U, 3U);
	expect(screen.columns == 20U, "columns at least 20");
	expect(screen.rows == 5U, "rows at least 5");
	zbl_ok_screen_init(&screen, 200U, 100U);
	expect(screen.columns == 80U, "columns at most 80");
	expect(screen.rows == 34U, "rows at most 34");

	/* A whole row is cut to the width and does not join an open row. */
	zbl_ok_screen_init(&screen, 20U, 5U);
	(void)zbl_ok_screen_write(&screen, "open", 4U);
	fill(longer, 'q', 99U);
	zbl_ok_screen_row_add(&screen, longer, 2);
	view_of(&screen, NULL, NULL, 0U, &view);
	expect(strcmp(view.text, "open") == 0, "the open row stays");
	view_of(&screen, NULL, NULL, 1U, &view);
	expect(view.length == 20U, "a whole row is cut");
	expect(view.mark == 2, "the whole row keeps its mark");
	(void)zbl_ok_screen_write(&screen, "z", 1U);
	expect(screen.count == 3U, "text after a whole row starts a new row");
}
