/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the calculator's history as drawn (calculator/history-view.c,
 * within calculator/view.c): pictures of the pane, of the card over the keys,
 * of none, of many, of long ones, dark and with the question; the headings at
 * the turn of a day; the rows found at a height; the scroll to the oldest; and
 * what the presses choose.  The texts drawn are watched through a wrapper.
 *
 *   calculator-history-view-host-test OUTDIR FONT FALLBACK
 */

#include "userland/desktop/calculator/input.h"
#include "userland/desktop/calculator/view.h"

#include <keiland/keiland_appearance.h>
#include <keiland/keiland_key.h>
#include <keiland/keiland_text.h>
#include <keiland/keiland_theme.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most texts one frame is watched for, and the room of one. */
#define TEST_DRAWN_MAX	4096
#define TEST_DRAWN_ROOM	96

/* The largest picture: 1200 by 1000 units. */
#define TEST_PIXELS_MAX	(1200L * 1000L)

/* The failures printed; more are only counted. */
#define TEST_PRINTED_MAX	30

/*
 * 2026-03-15 12:00:00, and the midnights that began that day and the one
 * before, in seconds since 1970 in UTC (20527 days after 1970-01-01).
 */
#define TEST_NOON		1773576000
#define TEST_TODAY		1773532800
#define TEST_YESTERDAY		1773446400

/* One text drawn. */
struct test_drawn {
	int x;
	int baseline;
	int width;
	unsigned pixels;
	char text[TEST_DRAWN_ROOM];
};

/* The appearance the stub below tells. */
static unsigned test_appearance = KL_APPEARANCE_LIGHT;

/* The library's setting of the theme, for the pictures. */
void keiui_theme_set(unsigned appearance, unsigned accent);

int __real_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __wrap_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);

/*
 * The failures counted so far; the run fails when it is not zero.
 */
static int test_failures;

/*
 * The texts the last frame drew.
 */
static struct test_drawn test_drawn[TEST_DRAWN_MAX];
static int test_drawn_count;

/*
 * The window under test, the history it shows, and what was chosen since
 * the last click.
 */
static struct kl_text test_text;
static struct kl_canvas test_canvas;
static struct kl_style test_style;
static struct kl_ui *test_ui;
static uint32_t test_pixels[TEST_PIXELS_MAX];
static struct calc_view test_view;
static struct calc_engine test_engine;
static struct calc_history test_history;
static int test_width;
static int test_height;
static uint64_t test_now = 1000000U;
static const char *test_out;
static enum calc_history_choice test_choice;
static int test_chosen;
static int test_answer;

static void test_pictures(void);
static void test_days(void);
static void test_scroll(void);
static void test_choices(void);
static void test_question(void);
static void test_long_ones(void);
static void test_fill(void);
static void test_add(const char *keys, int64_t when);
static void test_start(int width, int height, int history_width, int history_over);
static void test_frame(void);
static void test_settle(void);
static void test_click(int x, int y);
static void test_press_at(int x, int y);
static const struct test_drawn *test_find(const char *text, unsigned pixels);
static const struct test_drawn *test_find_last(const char *text);
static int test_count(const char *text);
static void test_write(const char *name);
static void test_expect(int condition, const char *what);

/*
 * Runs the tests.
 */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* The directory of the pictures and the two fonts. */
	if (argc != 4) {
		fprintf(stderr, "usage: calculator-history-view-host-test OUTDIR FONT FALLBACK\n");
		return 2;
	}

	/* Opens the fonts. */
	test_out = argv[1];
	error = kl_text_open(&test_text, argv[2], argv[3]);
	if (error != 0) {
		fprintf(stderr, "calculator-history-view-host-test: cannot open the fonts\n");
		return 2;
	}

	/* The style the frames are drawn with. */
	test_style.canvas = &test_canvas;
	test_style.text = &test_text;
	test_style.theme = kl_theme_default();
	test_style.glass = 0;

	/* Each group of cases. */
	test_pictures();
	test_days();
	test_scroll();
	test_choices();
	test_question();
	test_long_ones();

	/* Frees what the run holds. */
	if (test_ui != NULL) {
		kl_ui_destroy(test_ui);
		calc_view_release(&test_view);
	}

	/* The canvas and the fonts. */
	kl_canvas_release(&test_canvas);
	kl_text_close(&test_text);

	/* The verdict. */
	if (test_failures != 0) {
		printf("calculator-history-view-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("calculator-history-view-host-test: PASS\n");
	return 0;
}

/* Stands in for the system's appearance. */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;

	/* The appearance that the test chose. */
	return test_appearance;
}

/* Watches the texts drawn. */
int
__wrap_kl_text_draw(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	size_t length,
	unsigned pixels,
	int bold,
	kl_color color)
{
	struct test_drawn *drawn;
	int result;

	/* Records the text drawn, while there is room. */
	if (test_drawn_count < TEST_DRAWN_MAX && length < TEST_DRAWN_ROOM) {
		drawn = &test_drawn[test_drawn_count];
		drawn->x = x;
		drawn->baseline = baseline;
		drawn->pixels = pixels;
		drawn->width = kl_text_width(text, string, length, pixels, bold);
		memcpy(drawn->text, string, length);
		drawn->text[length] = '\0';
		test_drawn_count++;
	}

	/* Draws it as the library does. */
	result = __real_kl_text_draw(text, canvas, x, baseline, string, length, pixels, bold, color);

	/* Succeeded: what the library returned. */
	return result;
}

/* Draws the history in a pane and over the keys, empty, full, dark and asked about. */
static void
test_pictures(void)
{
	const struct kl_rect *card;
	struct kl_glass_panel panels[4];
	size_t count;
	int i;

	/* In a pane, with today's, yesterday's and earlier ones. */
	test_start(640, 540, 260, 0);
	test_fill();
	test_settle();
	test_write("light-pane");
	test_expect(test_view.layout.key_count == 20, "pane: the keys stay");
	count = calc_view_panels(&test_view, panels, 4U);
	test_expect(count == 3U && panels[2].x == test_view.layout.history.x, "pane: three panels");

	/* The pointer over the first row lights its ground. */
	card = &test_view.layout.history;
	kl_ui_pointer_motion(test_ui, (double)(card->x + 40), (double)(card->y + 44 + 28 + 26));
	test_settle();
	test_write("light-pane-hover");

	/* Over the keys, with the close button and no key. */
	test_start(360, 540, 0, 1);
	test_fill();
	test_settle();
	test_write("light-over");
	test_expect(test_view.layout.key_count == 0, "over: no key");
	count = calc_view_panels(&test_view, panels, 4U);
	test_expect(count == 2U, "over: two panels");

	/* None yet, then two hundred. */
	test_start(640, 540, 260, 0);
	test_settle();
	test_write("light-pane-empty");
	test_expect(test_find("No calculations yet", 0U) != NULL, "empty words");
	/* Two expressions in turn, as the newest one again is not added. */
	for (i = 0; i < CALC_HISTORY_MAX; i++)
		test_add(i % 2 == 0 ? "12+34=" : "56*7=", TEST_NOON);

	/* The list at rest. */
	test_settle();
	test_write("light-pane-200");

	/* Dark, and the question on top. */
	test_appearance = KL_APPEARANCE_DARK;
	keiui_theme_set(KL_APPEARANCE_DARK, 0U);
	test_style.theme = kl_theme_default();
	test_start(640, 540, 260, 0);
	test_fill();
	test_settle();
	test_write("dark-pane");
	test_view.confirming = 1;
	test_settle();
	test_write("dark-question");
	test_start(360, 540, 0, 1);
	test_fill();
	test_settle();
	test_write("dark-over");
	test_appearance = KL_APPEARANCE_LIGHT;
	keiui_theme_set(KL_APPEARANCE_LIGHT, 0U);
	test_style.theme = kl_theme_default();
}

/* The headings at the turn of a day, and the rows found at a height. */
static void
test_days(void)
{
	const struct test_drawn *today;
	const struct test_drawn *yesterday;
	const struct test_drawn *earlier;
	const struct kl_rect *card;
	int top;
	int found;

	/* One entry each side of both midnights, the newest added last. */
	test_start(640, 540, 260, 0);
	test_add("1=", TEST_YESTERDAY - 1);
	test_add("2=", TEST_YESTERDAY);
	test_add("3=", TEST_TODAY - 1);
	test_add("4=", TEST_TODAY);
	test_settle();
	today = test_find("Today", 12U);
	yesterday = test_find("Yesterday", 12U);
	earlier = test_find("Earlier", 12U);
	test_expect(today != NULL && yesterday != NULL && earlier != NULL, "headings drawn");
	test_expect(test_count("Yesterday") == 1, "yesterday once");
	if (today != NULL && yesterday != NULL && earlier != NULL) {
		/* A heading of 28, rows of 52: today's one row, yesterday's two, then earlier. */
		test_expect(yesterday->baseline - today->baseline == 80, "yesterday after one row");
		test_expect(earlier->baseline - yesterday->baseline == 132, "earlier after two rows");
	}

	/* The rows' viewport starts below the title of 44. */
	card = &test_view.layout.history;
	top = card->y + 44;
	found = calc_history_view_at(&test_view.history_view, card, &test_history, TEST_NOON, (double)(top + 1));
	test_expect(found == -1, "heading is no row");
	found = calc_history_view_at(&test_view.history_view, card, &test_history, TEST_NOON, (double)(top + 28));
	test_expect(found == 0, "first row");
	found = calc_history_view_at(&test_view.history_view, card, &test_history, TEST_NOON, (double)(top + 107));
	test_expect(found == -1, "yesterday's heading");
	found = calc_history_view_at(&test_view.history_view, card, &test_history, TEST_NOON, (double)(top + 108));
	test_expect(found == 1, "second row");
	found = calc_history_view_at(&test_view.history_view, card, &test_history, TEST_NOON, (double)(top + 160));
	test_expect(found == 2, "third row");
	found = calc_history_view_at(&test_view.history_view, card, &test_history, TEST_NOON, (double)(card->y + 10));
	test_expect(found == -1, "the title is no row");
}

/* Two hundred entries scroll to the oldest, and only the rows in sight are drawn. */
static void
test_scroll(void)
{
	const struct kl_rect *card;
	int found;
	int i;

	/* The oldest answers 7, the newer ones 3 and 4 in turn. */
	test_start(640, 540, 260, 0);
	test_add("7=", TEST_TODAY);
	for (i = 1; i < CALC_HISTORY_MAX; i++)
		test_add(i % 2 == 0 ? "3=" : "4=", TEST_NOON);

	/* The list at rest again. */
	test_settle();
	test_expect(test_view.history_view.content_height == 28 + 200 * 52, "content height");
	test_expect(test_find("7", 17U) == NULL, "oldest out of sight");
	test_expect(test_count("3") < 30, "only rows in sight drawn");

	/* The wheel to the end. */
	card = &test_view.layout.history;
	kl_ui_pointer_motion(test_ui, (double)(card->x + 40), (double)(card->y + 200));
	for (i = 0; i < 100; i++) {
		test_now += 20000U;
		(void)kl_ui_wheel(test_ui, 0.0, 200.0, test_now);
		test_frame();
	}

	/* Comes to rest at the end. */
	test_settle();
	test_write("light-pane-200-end");
	test_expect(test_find("7", 17U) != NULL, "oldest in sight at the end");
	found = calc_history_view_at(&test_view.history_view, card, &test_history, TEST_NOON,
	    (double)(card->y + card->height - 8 - 1));
	test_expect(found == 199, "last row at the foot");
}

/* A press, a second press at once, Clear and the close button. */
static void
test_choices(void)
{
	const struct test_drawn *drawn;
	const struct kl_rect *card;
	int x;
	int y;

	/* A press on the first row asks to insert; a second at once to recall. */
	test_start(640, 540, 260, 0);
	test_fill();
	test_settle();
	card = &test_view.layout.history;
	x = card->x + 60;
	y = card->y + 44 + 28 + 26;
	test_click(x, y);
	test_expect(test_choice == CALC_HISTORY_INSERT && test_chosen == 0, "insert");
	test_press_at(x, y);
	test_expect(test_choice == CALC_HISTORY_RECALL && test_chosen == 0, "recall");
	test_now += 2000000U;
	test_click(x, y + 52);
	test_expect(test_choice == CALC_HISTORY_INSERT && test_chosen == 1, "insert the second");

	/* A press on a heading chooses nothing. */
	test_now += 2000000U;
	test_click(x, card->y + 44 + 10);
	test_expect(test_choice == CALC_HISTORY_NOTHING, "heading chooses nothing");

	/* Clear asks first. */
	drawn = test_find("Clear", 0U);
	test_expect(drawn != NULL, "clear drawn");
	if (drawn != NULL) {
		test_click(drawn->x + 4, drawn->baseline - 4);
		test_expect(test_choice == CALC_HISTORY_CLEAR_ASKED, "clear asked");
	}

	/* With nothing, Clear does nothing. */
	test_start(640, 540, 260, 0);
	test_settle();
	drawn = test_find("Clear", 0U);
	if (drawn != NULL) {
		test_click(drawn->x + 4, drawn->baseline - 4);
		test_expect(test_choice == CALC_HISTORY_NOTHING, "empty: clear does nothing");
	}

	/* The close button of the card over the keys, at its right. */
	test_start(360, 540, 0, 1);
	test_fill();
	test_settle();
	card = &test_view.layout.history;
	x = card->x + card->width - 12 - test_style.theme->control_height / 2;
	test_click(x, card->y + 22);
	test_expect(test_choice == CALC_HISTORY_CLOSE, "close");
}

/* The question: Esc keeps, "Clear" removes, and nothing under it is pressed. */
static void
test_question(void)
{
	const struct test_drawn *drawn;
	const struct kl_rect *card;

	/* A pane with entries, to ask about. */
	test_start(640, 540, 260, 0);
	test_fill();
	test_view.confirming = 1;
	test_settle();
	test_expect(test_find("Cancel", 0U) != NULL, "question drawn");
	test_expect(test_answer == -1, "unanswered");

	/* A press on a row under the veil chooses nothing. */
	card = &test_view.layout.history;
	test_click(card->x + 60, card->y + 44 + 28 + 26);
	test_expect(test_choice == CALC_HISTORY_NOTHING, "veil over the rows");

	/* Esc. */
	test_answer = -1;
	(void)kl_ui_key(test_ui, KL_KEY_ESC, 1, 0U);
	test_frame();
	test_expect(test_answer == 1, "esc keeps");

	/* The main button, drawn after the history's own Clear. */
	test_settle();
	drawn = test_find_last("Clear");
	test_expect(drawn != NULL && test_count("Clear") == 2, "two clears");
	if (drawn != NULL) {
		test_click(drawn->x + 4, drawn->baseline - 4);
		test_expect(test_answer == 0, "clear answered");
	}
}

/* A long expression is cut after its beginning; a long answer takes a power of ten. */
static void
test_long_ones(void)
{
	const struct test_drawn *drawn;
	const struct kl_rect *card;
	size_t length;
	int found;
	int i;
	int order;

	/* A long expression in a narrow pane. */
	test_start(640, 540, 260, 0);
	test_add("1234567890+1234567890+1234567890+1234567890+1234567890=", TEST_NOON);
	test_settle();
	test_write("light-pane-long");
	card = &test_view.layout.history;
	found = 0;
	for (i = 0; i < test_drawn_count; i++) {
		drawn = &test_drawn[i];
		if (drawn->pixels != 13U || drawn->x < card->x)
			continue;

		/* Only a text cut with a mark is looked at. */
		length = strlen(drawn->text);
		if (length < 3U)
			continue;

		/* The mark is the text's last character. */
		order = strcmp(drawn->text + length - 3U, "\xe2\x80\xa6");
		if (order != 0)
			continue;

		/* The cut one. */
		found = 1;
		test_expect(strncmp(drawn->text, "1,234,567,890 + ", 16U) == 0, "beginning shown");
		test_expect(drawn->x >= card->x + 12 && drawn->x + drawn->width <= card->x + card->width - 12 + 1, "cut inside");
	}

	/* It was drawn. */
	test_expect(found == 1, "cut with a mark");

	/* A narrow pane: the answer takes a power of ten and fits. */
	test_start(640, 540, 180, 0);
	test_add("123456789012345=", TEST_NOON);
	test_settle();
	test_write("light-pane-narrow");
	card = &test_view.layout.history;
	for (i = 0; i < test_drawn_count; i++) {
		drawn = &test_drawn[i];
		if (drawn->pixels == 17U && drawn->x >= card->x)
			test_expect(drawn->x >= card->x + 12 && drawn->x + drawn->width <= card->x + card->width - 12, "answer inside");
	}
}

/* Fills the history: two today, one yesterday, two earlier. */
static void
test_fill(void)
{
	test_add("170!=", TEST_YESTERDAY - 500000);
	test_add("2^0.5=", TEST_YESTERDAY - 1);
	test_add("1234567.891*1000=", TEST_TODAY - 3600);
	test_add("(12+3)*4=", TEST_TODAY + 60);
	test_add("12.5*4+10=", TEST_NOON - 60);
}

/* Calculates what keys type ("S" for sine) and adds it, made at when. */
static void
test_add(
	const char *keys,
	int64_t when)
{
	char one[2];
	size_t i;

	/* One character at a time. */
	one[1] = '\0';
	calc_engine_init(&test_engine);
	for (i = 0; keys[i] != '\0'; i++) {
		one[0] = keys[i];
		calc_input_text(&test_engine, one, 0);
	}

	/* The keys made a calculation. */
	test_expect(test_engine.answered != 0, "calculated");
	calc_history_add(&test_history, when, test_engine.unit, &test_engine.expression, &test_engine.answer);
}

/* Starts a window of a size with the history in a pane or over the keys, and none yet. */
static void
test_start(
	int width,
	int height,
	int history_width,
	int history_over)
{
	int error;

	/* A view already open is let go first. */
	if (test_ui != NULL) {
		kl_ui_destroy(test_ui);
		calc_view_release(&test_view);
	}

	/* A new view and widgets. */
	test_ui = kl_ui_create();
	error = calc_view_init(&test_view);
	if (test_ui == NULL || error != 0) {
		printf("calculator-history-view-host-test: cannot start\n");
		exit(2);
	}

	/* A history kept in memory only. */
	error = calc_history_open(&test_history, "");
	if (error != 0)
		exit(2);

	/* An empty calculator beside it. */
	calc_engine_init(&test_engine);
	test_view.wish.history_width = history_width;
	test_view.wish.history_over = history_over;
	test_view.history = &test_history;
	test_view.now = TEST_NOON;
	test_width = width;
	test_height = height;
	test_choice = CALC_HISTORY_NOTHING;
	test_chosen = -1;
	test_answer = -1;
}

/* Lays out and draws one frame, noting what it chose. */
static void
test_frame(void)
{
	int error;

	/* The pictures have room for so many pixels. */
	if ((long)test_width * (long)test_height > TEST_PIXELS_MAX) {
		printf("calculator-history-view-host-test: picture too large\n");
		exit(2);
	}

	/* A canvas of the window's size, in place of the one before. */
	kl_canvas_release(&test_canvas);
	error = kl_canvas_init(&test_canvas, test_pixels, (size_t)test_width, test_width, test_height);
	if (error != 0)
		exit(2);

	/* At 100 %. */
	kl_canvas_set_scale(&test_canvas, 96U);
	memset(test_pixels, 0, (size_t)test_width * (size_t)test_height * sizeof(test_pixels[0]));
	test_drawn_count = 0;
	test_now += 20000U;
	calc_view_layout(&test_view, &test_style, test_width, test_height);
	calc_view_draw(&test_view, test_ui, &test_style, &test_engine, test_now);
	if (test_view.choice != CALC_HISTORY_NOTHING) {
		test_choice = test_view.choice;
		test_chosen = test_view.history_view.chosen;
	}

	/* And the question's answer. */
	if (test_view.answer >= 0)
		test_answer = test_view.answer;
}

/* Draws frames until nothing more moves. */
static void
test_settle(void)
{
	int i;

	/* Frames until nothing moves. */
	for (i = 0; i < 200; i++) {
		test_frame();
		if (i > 2 && test_view.moving == 0 && test_view.changed == 0)
			return;

		/* A tenth of a second to the next frame. */
		test_now += 100000U;
	}

	/* It never came to rest. */
	test_expect(0, "never at rest");
}

/* Clicks a point, long after any other click, and draws the frames that answer it. */
static void
test_click(
	int x,
	int y)
{
	test_now += 1000000U;
	test_press_at(x, y);
}

/* Clicks a point at once and draws one frame for it. */
static void
test_press_at(
	int x,
	int y)
{
	test_choice = CALC_HISTORY_NOTHING;
	test_chosen = -1;
	test_now += 50000U;
	kl_ui_pointer_motion(test_ui, (double)x, (double)y);
	kl_ui_pointer_button(test_ui, 1, test_now);
	test_now += 30000U;
	kl_ui_pointer_button(test_ui, 0, test_now);
	test_frame();
}

/* Finds a text drawn in the last frame, of a size or of any (0). */
static const struct test_drawn *
test_find(
	const char *text,
	unsigned pixels)
{
	int i;
	int order;

	/* The first drawing of the text, of that size when one is given. */
	for (i = 0; i < test_drawn_count; i++) {
		if (pixels != 0U && test_drawn[i].pixels != pixels)
			continue;

		/* Its text is compared. */
		order = strcmp(test_drawn[i].text, text);
		if (order == 0)
			return &test_drawn[i];
	}

	/* None. */
	return NULL;
}

/* Finds the last drawing of a text in the last frame. */
static const struct test_drawn *
test_find_last(
	const char *text)
{
	int i;
	int order;

	/* From the last drawing back. */
	for (i = test_drawn_count - 1; i >= 0; i--) {
		order = strcmp(test_drawn[i].text, text);
		if (order == 0)
			return &test_drawn[i];
	}

	/* None. */
	return NULL;
}

/* Counts the drawings of a text in the last frame. */
static int
test_count(
	const char *text)
{
	int count;
	int i;
	int order;

	/* Counts the drawings that match. */
	count = 0;
	for (i = 0; i < test_drawn_count; i++) {
		order = strcmp(test_drawn[i].text, text);
		if (order == 0)
			count++;
	}

	/* Succeeded: how many. */
	return count;
}

/* Writes the canvas as a PPM picture. */
static void
test_write(
	const char *name)
{
	char path[1024];
	FILE *file;
	uint32_t pixel;
	int x;
	int y;

	/* The picture as a binary PPM. */
	sprintf(path, "%.800s/%s.ppm", test_out, name);
	file = fopen(path, "wb");
	if (file == NULL) {
		test_expect(0, "picture file");
		return;
	}

	/* The header, then the pixels. */
	fprintf(file, "P6\n%d %d\n255\n", test_canvas.width, test_canvas.height);
	for (y = 0; y < test_canvas.height; y++) {
		for (x = 0; x < test_canvas.width; x++) {
			pixel = test_pixels[(size_t)y * test_canvas.stride + (size_t)x];
			fputc((int)((pixel >> 16) & 0xffU), file);
			fputc((int)((pixel >> 8) & 0xffU), file);
			fputc((int)(pixel & 0xffU), file);
		}
	}

	/* The file is done with. */
	fclose(file);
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
