/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The long text of the box of the title bar the layer for a plain Wayland
 * compositor draws: its editing (apps/libkeiland/linux/edit-text.c) and its
 * field (chrome-field.c), drawn and driven with the library's drawing, text
 * and widgets.  Japanese and emoji, the room's end at it and one byte past
 * it, the selection replaced, a pasted text's lines, the words, undo, the
 * pointer, what an input method composes.
 *
 *   keiland-chrome-text-host-test REGULAR-FONT FALLBACK-FONT [time]
 *
 * With "time" it draws a full text instead and prints how long the frame
 * after a key takes, on average over a hundred keys.
 */

#include "apps/libkeiland/linux/chrome-private.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The field's control ID and rectangle (units), its margin and its text's size, as chrome-field.c has them. */
#define TEST_ID			7U
#define TEST_X			20
#define TEST_Y			6
#define TEST_WIDTH		400
#define TEST_HEIGHT		30
#define TEST_SIDE		12
#define TEST_SIZE		14U

/* The canvas's size in pixels (room for the field at twice its size). */
#define TEST_PIXELS_WIDE	900
#define TEST_PIXELS_HIGH	90

/* The evdev codes pressed (linux/input-event-codes.h). */
#define TEST_KEY_ESC		1U
#define TEST_KEY_BACKSPACE	14U
#define TEST_KEY_ENTER		28U
#define TEST_KEY_A		30U
#define TEST_KEY_Z		44U
#define TEST_KEY_X		45U
#define TEST_KEY_C		46U
#define TEST_KEY_V		47U
#define TEST_KEY_B		48U
#define TEST_KEY_HOME		102U
#define TEST_KEY_LEFT		105U
#define TEST_KEY_RIGHT		106U
#define TEST_KEY_END		107U
#define TEST_KEY_DELETE		111U

/* A word of three Japanese characters of three bytes each, and an emoji of four. */
#define TEST_JAPANESE		"\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"
#define TEST_EMOJI		"\xf0\x9f\x98\x80"

/* How many keys the time is averaged over. */
#define TEST_KEYS		100U

static void check(const char *what, int condition);
static void check_text(const char *what, const char *text);
static void test_editing(void);
static void test_room(void);
static void test_words(void);
static void test_keys(void);
static void test_clipboard(void);
static void test_composing(void);
static void test_pointer(unsigned scale);
static void test_scroll(void);
static void test_time(unsigned scale, const char *filler, const char *label);
static void start(const char *string, unsigned scale);
static unsigned frame(void);
static unsigned key(uint32_t code, unsigned modifiers);
static void compose(const char *string, int begin, int end);
static unsigned commit(const char *string);
static void pointer(double x, int button);
static double place(size_t offset);
static void fill(char *string, size_t size, const char *head, const char *filler);
static void test_copy(struct kl_window *window, const char *string, size_t length);
static size_t test_paste(struct kl_window *window, char *string, size_t size);
static double test_seconds(void);

/* The failures counted. */
static int failures;

/* The canvas, the text, the widgets and the field. */
static uint32_t pixels[TEST_PIXELS_WIDE * TEST_PIXELS_HIGH];
static struct kl_canvas canvas;
static struct kl_text text;
static struct kl_style style;
static struct kl_ui *ui;
static struct chrome_field *field;
static struct kl_rect rect = { TEST_X, TEST_Y, TEST_WIDTH, TEST_HEIGHT };
static unsigned canvas_scale;
static uint64_t now_us;

/* The clipboard, and a window to name it by. */
static char clipboard[32768];
static size_t clipboard_length;
static int fake_window;

int
main(
	int argc,
	char **argv)
{
	int error;
	int timing;

	/* The fonts. */
	if (argc < 3) {
		printf("usage: %s REGULAR-FONT FALLBACK-FONT [time]\n", argv[0]);
		return 2;
	}
	error = kl_text_open(&text, argv[1], argv[2]);
	if (error != 0) {
		printf("keiland-chrome-text-host-test: FAIL (cannot open the fonts)\n");
		return 1;
	}
	error = kl_canvas_init(&canvas, pixels, TEST_PIXELS_WIDE, TEST_PIXELS_WIDE, TEST_PIXELS_HIGH);
	if (error != 0) {
		printf("keiland-chrome-text-host-test: FAIL (no canvas)\n");
		return 1;
	}
	style.canvas = &canvas;
	style.text = &text;
	style.theme = kl_theme_default();

	/* The time of a key's frame, at the plain scale and at twice it. */
	timing = 0;
	if (argc > 3 && strcmp(argv[3], "time") == 0)
		timing = 1;
	if (timing) {
		test_time(KL_SCALE_BASE, "a", "ASCII 100%");
		test_time(KL_SCALE_BASE, TEST_JAPANESE, "Japanese 100%");
		test_time(2U * KL_SCALE_BASE, "a", "ASCII 200%");
	} else {
		test_editing();
		test_room();
		test_words();
		test_keys();
		test_clipboard();
		test_composing();
		test_pointer(KL_SCALE_BASE);
		test_pointer(KL_SCALE_BASE * 3U / 2U);
		test_scroll();
	}

	/* What was made. */
	kl_ui_destroy(ui);
	free(field);
	kl_canvas_release(&canvas);
	kl_text_close(&text);

	/* The result. */
	if (failures != 0) {
		printf("keiland-chrome-text-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("keiland-chrome-text-host-test: PASS\n");
	return 0;
}

/* The editing itself: characters whole, control characters and broken bytes left out, what an input method deletes. */
static void
test_editing(void)
{
	static struct chrome_text line;
	int changed;

	/* Japanese and an emoji are stepped over and erased whole. */
	keiui_chrome_text_set(&line, "a" TEST_JAPANESE TEST_EMOJI);
	check("the length is in bytes", line.length == 14U && line.caret == 14U && line.anchor == 14U);
	keiui_chrome_text_move(&line, KEIUI_CHROME_LEFT, 0);
	check("Left goes over the emoji", line.caret == 10U);
	keiui_chrome_text_move(&line, KEIUI_CHROME_LEFT, 1);
	check("Shift+Left selects a Japanese character", line.caret == 7U && line.anchor == 10U);
	keiui_chrome_text_move(&line, KEIUI_CHROME_RIGHT, 1);
	keiui_chrome_text_move(&line, KEIUI_CHROME_LEFT, 0);
	check("Shift+Right back leaves nothing selected", line.caret == 7U && line.anchor == 7U);
	keiui_chrome_text_move(&line, KEIUI_CHROME_RIGHT, 1);
	keiui_chrome_text_move(&line, KEIUI_CHROME_LEFT, 0);
	check("Left with a selection made rightwards goes to its start", line.caret == 7U && line.anchor == 7U);
	keiui_chrome_text_move(&line, KEIUI_CHROME_END, 0);
	changed = keiui_chrome_text_backspace(&line);
	check("Backspace erases the emoji whole", changed == 1 && line.length == 10U);
	keiui_chrome_text_move(&line, KEIUI_CHROME_HOME, 0);
	(void)keiui_chrome_text_delete(&line);
	(void)keiui_chrome_text_delete(&line);
	check_text("Delete erases a character at a time", line.text);
	check("Delete leaves two characters", strcmp(line.text, "\xe6\x9c\xac\xe8\xaa\x9e") == 0 && line.caret == 0U);

	/* Lines, tabs and DEL are left out, as are a lone continuation byte and a character cut short. */
	keiui_chrome_text_set(&line, "a\nb\r\nc\td\x7f" "e\x80" "f\xe6\x97");
	check("control characters and broken bytes go", strcmp(line.text, "abcdef") == 0 && line.length == 6U);

	/* A string of nothing a box holds changes nothing. */
	changed = keiui_chrome_text_insert(&line, "\n\r\t");
	check("only control characters change nothing", changed == 0 && line.length == 6U);

	/* The selection is replaced. */
	line.anchor = 1U;
	line.caret = 5U;
	(void)keiui_chrome_text_insert(&line, TEST_JAPANESE);
	check("the selection is replaced", strcmp(line.text, "a" TEST_JAPANESE "f") == 0 && line.caret == 10U && line.anchor == 10U);

	/* Bytes around a selection are erased, whole characters. */
	keiui_chrome_text_set(&line, "ab\xe6\x97\xa5" "cd");
	line.caret = 5U;
	line.anchor = 5U;
	changed = keiui_chrome_text_delete_around(&line, 1U, 0U);
	check("a byte before erases the whole character", changed == 1 && strcmp(line.text, "abcd") == 0 && line.caret == 2U);
	keiui_chrome_text_set(&line, "ab\xe6\x97\xa5" "cd");
	line.caret = 5U;
	line.anchor = 5U;
	(void)keiui_chrome_text_delete_around(&line, 3U, 1U);
	check("before and after", strcmp(line.text, "abd") == 0 && line.caret == 2U && line.anchor == 2U);
}

/* The room: 8191 bytes, a byte over, a character that does not fit, and a selection that makes room. */
static void
test_room(void)
{
	static struct chrome_text line;
	static char string[KEIUI_CHROME_TEXT_SIZE + 64U];
	int changed;

	/* Exactly the room. */
	memset(string, 'a', KEIUI_CHROME_TEXT_MOST);
	string[KEIUI_CHROME_TEXT_MOST] = '\0';
	keiui_chrome_text_set(&line, string);
	check("8191 bytes fit", line.length == 8191U && line.text[8191] == '\0');
	changed = keiui_chrome_text_insert(&line, "a");
	check("a byte more does not", changed == 0 && line.length == 8191U);

	/* A byte over is cut. */
	memset(string, 'a', KEIUI_CHROME_TEXT_MOST + 1U);
	string[KEIUI_CHROME_TEXT_MOST + 1U] = '\0';
	keiui_chrome_text_set(&line, string);
	check("8192 bytes are cut to 8191", line.length == 8191U);

	/* A character of three bytes with two left is left out whole. */
	memset(string, 'a', 8189U);
	strcpy(string + 8189U, TEST_JAPANESE);
	keiui_chrome_text_set(&line, string);
	check("a character that does not fit is left out", line.length == 8189U && line.text[8189] == '\0');

	/* A selection's bytes make room for what replaces it. */
	memset(string, 'a', KEIUI_CHROME_TEXT_MOST);
	string[KEIUI_CHROME_TEXT_MOST] = '\0';
	keiui_chrome_text_set(&line, string);
	line.anchor = 0U;
	line.caret = 3U;
	(void)keiui_chrome_text_insert(&line, TEST_JAPANESE);
	check("a selection makes room", line.length == 8191U && line.caret == 3U && memcmp(line.text, "\xe6\x97\xa5" "a", 4U) == 0);
}

/* Words, by the library's rule: letters, digits, the underscore and every byte past ASCII. */
static void
test_words(void)
{
	static struct chrome_text line;
	static const size_t left[5] = { 15U, 13U, 8U, 0U, 0U };
	static const size_t right[5] = { 4U, 12U, 14U, 19U, 19U };
	unsigned index;

	/* Back from the end: html, a, home, file. */
	keiui_chrome_text_set(&line, "file:///home/a.html");
	for (index = 0U; index < 5U; index++) {
		keiui_chrome_text_move(&line, KEIUI_CHROME_WORD_LEFT, 0);
		check("a word back", line.caret == left[index] && line.anchor == left[index]);
	}

	/* And on again. */
	for (index = 0U; index < 5U; index++) {
		keiui_chrome_text_move(&line, KEIUI_CHROME_WORD_RIGHT, 0);
		check("a word on", line.caret == right[index]);
	}

	/* Japanese is one word with the letters by it. */
	keiui_chrome_text_set(&line, "a/x" TEST_JAPANESE);
	keiui_chrome_text_move(&line, KEIUI_CHROME_WORD_LEFT, 1);
	check("Japanese goes with its word", line.caret == 2U && line.anchor == 12U);
}

/* The field's keys: characters, the editing keys, undo, Enter and Esc. */
static void
test_keys(void)
{
	unsigned changes;

	/* The whole text is selected, and a key replaces it. */
	start("file:///a.html", KL_SCALE_BASE);
	field->text.anchor = 0U;
	changes = key(TEST_KEY_A, 0U);
	check("a key replaces the selection", changes == KL_FIELD_CHANGED && strcmp(field->text.text, "a") == 0);
	(void)key(TEST_KEY_B, KL_MOD_SHIFT);
	(void)key(TEST_KEY_C, 0U);
	check("the typed text", strcmp(field->text.text, "aBc") == 0 && field->text.caret == 3U);

	/* Undo takes a change at a time, redo does it again. */
	changes = key(TEST_KEY_Z, KL_MOD_CTRL);
	check("Ctrl+Z", changes == KL_FIELD_CHANGED && strcmp(field->text.text, "aB") == 0);
	(void)key(TEST_KEY_Z, KL_MOD_CTRL);
	(void)key(TEST_KEY_Z, KL_MOD_CTRL);
	check("back to the start, selected", strcmp(field->text.text, "file:///a.html") == 0 && field->text.anchor == 0U && field->text.caret == 14U);
	changes = key(TEST_KEY_Z, KL_MOD_CTRL);
	check("nothing more to undo", changes == 0U);
	changes = key(TEST_KEY_Z, KL_MOD_CTRL | KL_MOD_SHIFT);
	check("Shift+Ctrl+Z", changes == KL_FIELD_CHANGED && strcmp(field->text.text, "a") == 0);

	/* The keys that move and select. */
	start("abc def", KL_SCALE_BASE);
	(void)key(TEST_KEY_HOME, 0U);
	check("Home", field->text.caret == 0U && field->text.anchor == 0U);
	(void)key(TEST_KEY_RIGHT, KL_MOD_SHIFT);
	check("Shift+Right", field->text.caret == 1U && field->text.anchor == 0U);
	(void)key(TEST_KEY_END, KL_MOD_SHIFT);
	check("Shift+End", field->text.caret == 7U && field->text.anchor == 0U);
	(void)key(TEST_KEY_LEFT, KL_MOD_CTRL);
	check("Ctrl+Left", field->text.caret == 4U && field->text.anchor == 4U);
	(void)key(TEST_KEY_LEFT, KL_MOD_CTRL | KL_MOD_SHIFT);
	check("Shift+Ctrl+Left", field->text.caret == 0U && field->text.anchor == 4U);
	(void)key(TEST_KEY_END, 0U);
	(void)key(TEST_KEY_HOME, KL_MOD_SHIFT);
	check("Shift+Home", field->text.caret == 0U && field->text.anchor == 7U);
	(void)key(TEST_KEY_A, KL_MOD_CTRL);
	check("Ctrl+A", field->text.caret == 7U && field->text.anchor == 0U);
	(void)key(TEST_KEY_END, 0U);
	changes = key(TEST_KEY_BACKSPACE, 0U);
	check("Backspace", changes == KL_FIELD_CHANGED && strcmp(field->text.text, "abc de") == 0);
	(void)key(TEST_KEY_HOME, 0U);
	changes = key(TEST_KEY_DELETE, 0U);
	check("Delete", changes == KL_FIELD_CHANGED && strcmp(field->text.text, "bc de") == 0);
	changes = key(TEST_KEY_LEFT, 0U);
	check("a move changes nothing", changes == 0U);

	/* An input method's commit and what it deletes. */
	changes = commit(TEST_JAPANESE);
	check("a commit goes in", changes == KL_FIELD_CHANGED && strcmp(field->text.text, TEST_JAPANESE "bc de") == 0);

	/* The ends. */
	changes = key(TEST_KEY_ENTER, 0U);
	check("Enter submits", changes == KL_FIELD_SUBMITTED);
	changes = key(TEST_KEY_ESC, 0U);
	check("Esc cancels", changes == KL_FIELD_CANCELLED);
}

/* Copy, cut and paste through the window's clipboard: lines taken out, the room kept. */
static void
test_clipboard(void)
{
	static char url[KEIUI_CHROME_TEXT_SIZE + 64U];
	unsigned changes;

	/* Copy and cut. */
	start("file:///a.html", KL_SCALE_BASE);
	field->text.anchor = 0U;
	clipboard_length = 0U;
	(void)key(TEST_KEY_C, KL_MOD_CTRL);
	check("copy", clipboard_length == 14U && memcmp(clipboard, "file:///a.html", 14U) == 0);
	changes = key(TEST_KEY_X, KL_MOD_CTRL);
	check("cut", changes == KL_FIELD_CHANGED && field->text.length == 0U);
	(void)key(TEST_KEY_Z, KL_MOD_CTRL);
	check("the cut undone", strcmp(field->text.text, "file:///a.html") == 0);

	/* A pasted text's lines and control characters go. */
	strcpy(clipboard, "about:\nblank\r\n\x01");
	clipboard_length = strlen(clipboard);
	(void)key(TEST_KEY_A, KL_MOD_CTRL);
	changes = key(TEST_KEY_V, KL_MOD_CTRL);
	check("a paste loses its lines", changes == KL_FIELD_CHANGED && strcmp(field->text.text, "about:blank") == 0);

	/* A long URL in, whole. */
	fill(url, 8000U, "file:///home/a.html#", "a");
	memcpy(clipboard, url, 8000U);
	clipboard_length = 8000U;
	(void)key(TEST_KEY_A, KL_MOD_CTRL);
	(void)key(TEST_KEY_V, KL_MOD_CTRL);
	check("8000 bytes paste whole", field->text.length == 8000U && strcmp(field->text.text, url) == 0);

	/* A longer one stops at the room's end. */
	memset(clipboard, 'b', 9000U);
	clipboard_length = 9000U;
	(void)key(TEST_KEY_A, KL_MOD_CTRL);
	(void)key(TEST_KEY_V, KL_MOD_CTRL);
	check("9000 bytes stop at 8191", field->text.length == 8191U && field->text.text[8190] == 'b');
	(void)key(TEST_KEY_Z, KL_MOD_CTRL);
	check("and undo as one change", field->text.length == 8000U);

	/* Typing at the room's end changes nothing. */
	fill(url, 8191U, "", "a");
	keiui_chrome_text_set(&field->text, url);
	changes = key(TEST_KEY_B, 0U);
	check("a key at the room's end", changes == 0U && field->text.length == 8191U);
}

/* What an input method composes is drawn at the caret and does not change the text until it is committed. */
static void
test_composing(void)
{
	unsigned changes;

	/* Over a selection of the whole text. */
	start("file:///a.html", KL_SCALE_BASE);
	field->text.anchor = 0U;
	(void)frame();
	compose(TEST_JAPANESE, 9, 9);
	changes = frame();
	check("composing changes nothing", changes == 0U && strcmp(field->text.text, "file:///a.html") == 0);
	check("the selection stays", field->text.anchor == 0U && field->text.caret == 14U);
	check("the composed text is shown in its place", strcmp(field->shown, TEST_JAPANESE) == 0);

	/* Given up. */
	compose("", 0, 0);
	changes = frame();
	check("a composing given up leaves the text", changes == 0U && strcmp(field->text.text, "file:///a.html") == 0 &&
	    field->text.anchor == 0U);

	/* In the middle, then committed. */
	field->text.anchor = 4U;
	field->text.caret = 4U;
	compose("ni", 2, 2);
	(void)frame();
	check("shown at the caret", strcmp(field->shown, "fileni:///a.html") == 0);
	compose("", 0, 0);
	changes = commit(TEST_JAPANESE);
	check("committed at the caret", changes == KL_FIELD_CHANGED && strcmp(field->text.text, "file" TEST_JAPANESE ":///a.html") == 0 &&
	    field->text.caret == 13U);
}

/* The pointer: a press puts the caret at the nearest character, a drag selects, a double click takes all. */
static void
test_pointer(
	unsigned scale)
{
	static char url[200];
	double at;

	/* A click just past a character's start goes to it; just before the next one's, to the next. */
	start("abcdefghijklmnop", scale);
	(void)key(TEST_KEY_HOME, 0U);
	(void)frame();
	at = place(5U) + 1.0;
	pointer(at, 1);
	pointer(at, 0);
	check("a click puts the caret", field->text.caret == 5U && field->text.anchor == 5U);
	now_us += 1000000U;
	at = place(9U) - 1.0;
	pointer(at, 1);
	pointer(at, 0);
	check("the nearer boundary", field->text.caret == 9U && field->text.anchor == 9U);

	/* A drag selects from where it went down. */
	now_us += 1000000U;
	pointer(place(3U), 1);
	kl_ui_pointer_motion(ui, place(10U), (double)(TEST_Y + TEST_HEIGHT / 2));
	(void)frame();
	pointer(place(10U), 0);
	check("a drag selects", field->text.anchor == 3U && field->text.caret == 10U);

	/* Past the ends. */
	now_us += 1000000U;
	pointer((double)(TEST_X + TEST_WIDTH - 2), 1);
	pointer((double)(TEST_X + TEST_WIDTH - 2), 0);
	check("past the text's end", field->text.caret == 16U);
	now_us += 1000000U;
	pointer((double)(TEST_X + 1), 1);
	pointer((double)(TEST_X + 1), 0);
	check("before its start", field->text.caret == 0U);

	/* A double click selects all. */
	now_us += 1000000U;
	pointer(place(4U), 1);
	pointer(place(4U), 0);
	now_us += 50000U;
	pointer(place(4U), 1);
	pointer(place(4U), 0);
	check("a double click selects all", field->text.anchor == 0U && field->text.caret == 16U);

	/* Far along a long text the click still lands on the character drawn there. */
	fill(url, 180U, "file:///", "abcdefg");
	start(url, scale);
	(void)key(TEST_KEY_END, 0U);
	(void)frame();
	now_us += 1000000U;
	at = place(170U) + 1.0;
	pointer(at, 1);
	pointer(at, 0);
	check("far along a long text", field->text.caret == 170U);

	/* Japanese: a click lands between whole characters. */
	start(TEST_JAPANESE TEST_JAPANESE, scale);
	(void)key(TEST_KEY_HOME, 0U);
	(void)frame();
	now_us += 1000000U;
	at = place(9U) + 2.0;
	pointer(at, 1);
	pointer(at, 0);
	check("a click among Japanese", field->text.caret == 9U);
}

/* The text scrolls so that the caret shows. */
static void
test_scroll(void)
{
	static char url[600];
	int width;
	int whole;

	/* The end: the last character at the right edge. */
	fill(url, 500U, "file:///", "a");
	start(url, KL_SCALE_BASE);
	(void)key(TEST_KEY_END, 0U);
	width = TEST_WIDTH - 2 * TEST_SIDE;
	whole = kl_text_place(&text, url, 500U, 500U, TEST_SIZE, 0);
	check("the end shows", field->scroll == whole - width);

	/* Home: the start. */
	(void)key(TEST_KEY_HOME, 0U);
	check("the start shows", field->scroll == 0);

	/* A short text after a long one shows from its start. */
	(void)key(TEST_KEY_END, 0U);
	(void)key(TEST_KEY_A, KL_MOD_CTRL);
	(void)key(TEST_KEY_B, 0U);
	check("a short text is not scrolled", field->scroll == 0);
}

/* The time from a key to its drawn frame, over a full text with the caret at its end. */
static void
test_time(
	unsigned scale,
	const char *filler,
	const char *label)
{
	static char url[KEIUI_CHROME_TEXT_SIZE];
	double before;
	double keys;
	double drag;
	unsigned index;
	uint32_t code;

	/* A text with room for a character, drawn a few times. */
	fill(url, 8190U, "file:///home/a.html#", filler);
	start(url, scale);
	(void)key(TEST_KEY_END, 0U);
	for (index = 0U; index < 3U; index++)
		(void)frame();

	/* Backspace and a character in turn, so that the text stays as long. */
	before = test_seconds();
	for (index = 0U; index < TEST_KEYS; index++) {
		code = TEST_KEY_BACKSPACE;
		if ((index & 1U) != 0U)
			code = TEST_KEY_A;
		(void)key(code, 0U);
	}
	keys = (test_seconds() - before) * 1000.0 / (double)TEST_KEYS;

	/* A drag's frames. */
	now_us += 1000000U;
	pointer((double)(TEST_X + 100), 1);
	before = test_seconds();
	for (index = 0U; index < TEST_KEYS; index++) {
		kl_ui_pointer_motion(ui, (double)(TEST_X + 100 + (int)index * 2), (double)(TEST_Y + TEST_HEIGHT / 2));
		(void)frame();
	}
	drag = (test_seconds() - before) * 1000.0 / (double)TEST_KEYS;
	pointer((double)(TEST_X + 300), 0);

	printf("%s: %zu bytes, %.2f ms per key, %.2f ms per frame of a drag (mean of %u)\n", label, field->text.length, keys, drag, TEST_KEYS);
	check("a key's frame within 8 ms", keys <= 8.0);
}

/* New widgets and a field with a text, the keyboard on it, drawn once at a scale. */
static void
start(
	const char *string,
	unsigned scale)
{
	/* Nothing from before. */
	if (ui != NULL)
		kl_ui_destroy(ui);
	free(field);
	canvas_scale = scale;
	kl_canvas_set_scale(&canvas, scale);

	/* The widgets, with the test's clipboard. */
	ui = kl_ui_create();
	field = calloc(1, sizeof(*field));
	if (ui == NULL || field == NULL) {
		printf("keiland-chrome-text-host-test: FAIL (no memory)\n");
		exit(1);
	}
	keiui_ui_set_window(ui, (struct kl_window *)&fake_window, test_copy, test_paste);

	/* The field with the keyboard. */
	keiui_chrome_text_set(&field->text, string);
	now_us += 1000000U;
	(void)frame();
	kl_ui_set_focus(ui, TEST_ID, 0U);
	(void)frame();
}

/* One frame with the field drawn; what it reports. */
static unsigned
frame(void)
{
	unsigned changes;

	now_us += 20000U;
	kl_ui_begin(ui, now_us);
	changes = keiui_chrome_field(ui, &style, TEST_ID, &rect, field, "Search");
	(void)kl_ui_end(ui, now_us);
	return changes;
}

/* A key pressed and the frame after it; what the field reports. */
static unsigned
key(
	uint32_t code,
	unsigned modifiers)
{
	unsigned changes;

	(void)kl_ui_key(ui, code, 1, modifiers);
	changes = frame();
	return changes;
}

/* The input method's composed text with its cursor. */
static void
compose(
	const char *string,
	int begin,
	int end)
{
	struct kl_window_event event;

	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_TEXT_PREEDIT;
	(void)snprintf(event.text, sizeof(event.text), "%s", string);
	event.begin = begin;
	event.end = end;
	(void)kl_ui_text(ui, &event);
}

/* The input method's committed text and the frame after it; what the field reports. */
static unsigned
commit(
	const char *string)
{
	struct kl_window_event event;
	unsigned changes;

	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_TEXT_COMMIT;
	(void)snprintf(event.text, sizeof(event.text), "%s", string);
	(void)kl_ui_text(ui, &event);
	changes = frame();
	return changes;
}

/* The left button pressed (1) or let go (0) at a place across the field, and the frame after it. */
static void
pointer(
	double x,
	int button)
{
	kl_ui_pointer_motion(ui, x, (double)(TEST_Y + TEST_HEIGHT / 2));
	now_us += 10000U;
	if (button) {
		field->press_x = x;
		field->pressed = 1;
	}
	(void)kl_ui_pointer_button(ui, button, now_us);
	(void)frame();
}

/* Where an offset of the text is drawn across (units), as the library draws it at the canvas's scale. */
static double
place(
	size_t offset)
{
	unsigned size;
	int device;

	size = (TEST_SIZE * canvas_scale + KL_SCALE_BASE / 2U) / KL_SCALE_BASE;
	device = kl_text_place(&text, field->text.text, field->text.length, offset, size, 0);
	return (double)(TEST_X + TEST_SIDE - field->scroll) + (double)device * (double)KL_SCALE_BASE / (double)canvas_scale;
}

/* Fills a string of a size (with its NUL after) with a head and then a filler repeated, whole characters, then 'a's. */
static void
fill(
	char *string,
	size_t size,
	const char *head,
	const char *filler)
{
	size_t length;
	size_t add;

	length = strlen(head);
	memcpy(string, head, length);
	add = strlen(filler);
	while (length + add <= size) {
		memcpy(string + length, filler, add);
		length += add;
	}
	while (length < size)
		string[length++] = 'a';
	string[length] = '\0';
}

/* The window's clipboard: what is copied is kept. */
static void
test_copy(
	struct kl_window *window,
	const char *string,
	size_t length)
{
	(void)window;
	if (length > sizeof(clipboard))
		length = sizeof(clipboard);
	memcpy(clipboard, string, length);
	clipboard_length = length;
}

/* The window's clipboard: as much of it as fits. */
static size_t
test_paste(
	struct kl_window *window,
	char *string,
	size_t size)
{
	size_t length;

	(void)window;
	length = clipboard_length;
	if (length > size)
		length = size;
	memcpy(string, clipboard, length);
	return length;
}

/* A monotonic time in seconds. */
static double
test_seconds(void)
{
	struct timespec spec;

	(void)clock_gettime(CLOCK_MONOTONIC, &spec);
	return (double)spec.tv_sec + (double)spec.tv_nsec / 1e9;
}

/* Counts a failed check. */
static void
check(
	const char *what,
	int condition)
{
	/* Only failures are told. */
	if (condition)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* A text that should end with a NUL within its room (the sanitizers watch the reading). */
static void
check_text(
	const char *what,
	const char *string)
{
	check(what, strlen(string) < KEIUI_CHROME_TEXT_SIZE);
}
