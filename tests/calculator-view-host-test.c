/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the calculator's window as drawn (calculator/view.c): pictures
 * of several states in several sizes, scales and appearances, the sizes the
 * answer is shown in, the breaking of long expressions, the caret brought into
 * sight and put where pressed, and the glass panels.  The texts and the caret
 * drawn are watched through wrappers.
 *
 *   calculator-view-host-test OUTDIR FONT FALLBACK
 */

#include "userland/desktop/calculator/input.h"
#include "userland/desktop/calculator/paste.h"
#include "userland/desktop/calculator/view.h"

#include <keiland/keiland_appearance.h>
#include <keiland/keiland_text.h>
#include <keiland/keiland_theme.h>
#include <keiland/keiland_tr.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most texts one frame is watched for, and the room of one. */
#define TEST_DRAWN_MAX	4096
#define TEST_DRAWN_ROOM	96

/* The largest picture: 1200 by 1000 units at 150 percent. */
#define TEST_PIXELS_MAX	(1800L * 1500L)

/* The failures printed; more are only counted. */
#define TEST_PRINTED_MAX	30

/* One text drawn. */
struct test_drawn {
	int x;
	int baseline;
	int width;
	unsigned pixels;
	int bold;
	char text[TEST_DRAWN_ROOM];
};

/* The appearance the stub below tells. */
static unsigned test_appearance = KL_APPEARANCE_LIGHT;

/* The library's setting of the theme, for the pictures. */
void keiui_theme_set(unsigned appearance, unsigned accent);

int __real_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __wrap_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
void __real_kl_canvas_round(struct kl_canvas *canvas, float x, float y, float width, float height, float radius, kl_color color);
void __wrap_kl_canvas_round(struct kl_canvas *canvas, float x, float y, float width, float height, float radius, kl_color color);

/*
 * The failures counted so far; the run fails when it is not zero.
 */
static int test_failures;

/*
 * What the last frame drew: the texts, and the caret's place.
 */
static struct test_drawn test_drawn[TEST_DRAWN_MAX];
static int test_drawn_count;
static int test_caret_drawn;
static float test_caret_x;
static float test_caret_y;
static float test_caret_height;

/*
 * The window under test.
 */
static struct kl_text test_text;
static struct kl_canvas test_canvas;
static struct kl_style test_style;
static struct kl_ui *test_ui;
static uint32_t test_pixels[TEST_PIXELS_MAX];
static struct calc_view test_view;
static struct calc_engine test_engine;
static int test_width;
static int test_height;
static unsigned test_scale;
static uint64_t test_now = 1000000U;
static const char *test_out;

static void test_pictures(void);
static void test_picture_marks(const char *look);
static void test_picture_scientific(const char *look, int width, int height, int functions, int inverse, const char *what);
static void test_picture_states(const char *look, int width, int height, unsigned scale);
static void test_answer_sizes(void);
static void test_raised(void);
static void test_marks(void);
static int test_right_of(int index);
static void test_languages(void);
static void test_translations(void);
static void test_words_inside(const char *words, const char *language);
static void test_breaks(void);
static void test_break_check(const char *what);
static void test_caret_in_sight(void);
static void test_press(void);
static void test_panels(void);
static void test_message(void);
static void test_start(int width, int height, unsigned scale);
static void test_type(const char *keys);
static void test_long(void);
static void test_frame(void);
static void test_settle(void);
static void test_click(int x, int y);
static const struct test_drawn *test_find(const char *text, unsigned pixels);
static const struct test_drawn *test_result(void);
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
		fprintf(stderr, "usage: calculator-view-host-test OUTDIR FONT FALLBACK\n");
		return 2;
	}

	/* Opens the fonts. */
	test_out = argv[1];
	error = kl_text_open(&test_text, argv[2], argv[3]);
	if (error != 0) {
		fprintf(stderr, "calculator-view-host-test: cannot open the fonts\n");
		return 2;
	}

	/* The style the frames are drawn with. */
	test_style.canvas = &test_canvas;
	test_style.text = &test_text;
	test_style.theme = kl_theme_default();
	test_style.glass = 0;

	/* Each group of cases. */
	test_pictures();
	test_answer_sizes();
	test_raised();
	test_marks();
	test_languages();
	test_translations();
	test_breaks();
	test_caret_in_sight();
	test_press();
	test_panels();
	test_message();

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
		printf("calculator-view-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("calculator-view-host-test: PASS\n");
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
		drawn->bold = bold;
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

/* Watches for the caret: the two units wide bar in the accent. */
void
__wrap_kl_canvas_round(
	struct kl_canvas *canvas,
	float x,
	float y,
	float width,
	float height,
	float radius,
	kl_color color)
{
	if (width == 2.0f && radius == 0.0f && color == test_style.theme->accent) {
		test_caret_drawn = 1;
		test_caret_x = x;
		test_caret_y = y;
		test_caret_height = height;
	}

	/* Draws it as the library does. */
	__real_kl_canvas_round(canvas, x, y, width, height, radius, color);
}

/* Draws the states of the specification in each size, scale and appearance. */
static void
test_pictures(void)
{
	static const int sizes[][2] = {{320, 480}, {360, 540}, {1200, 1000}};
	static const unsigned scales[] = {96U, 144U};
	size_t i;
	size_t j;

	/* Light and dark. */
	test_appearance = KL_APPEARANCE_LIGHT;
	keiui_theme_set(KL_APPEARANCE_LIGHT, 0U);
	test_style.theme = kl_theme_default();
	for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		for (j = 0; j < sizeof(scales) / sizeof(scales[0]); j++)
			test_picture_states("light", sizes[i][0], sizes[i][1], scales[j]);
	}

	/* And in the dark. */
	test_appearance = KL_APPEARANCE_DARK;
	keiui_theme_set(KL_APPEARANCE_DARK, 0U);
	test_style.theme = kl_theme_default();
	test_picture_states("dark", 360, 540, 96U);
	test_style.glass = 1;
	test_picture_states("glass", 360, 540, 96U);
	test_style.glass = 0;
	test_picture_marks("dark");
	test_appearance = KL_APPEARANCE_LIGHT;
	keiui_theme_set(KL_APPEARANCE_LIGHT, 0U);
	test_style.theme = kl_theme_default();
	test_picture_marks("light");

	/* Scientific: both groups side by side, and each group of a narrow window. */
	test_picture_scientific("light", 720, 540, 0, 0, "wide");
	test_picture_scientific("light", 720, 540, 0, 1, "wide-inverse");
	test_picture_scientific("light", 320, 480, 0, 0, "digits");
	test_picture_scientific("light", 320, 480, 1, 0, "functions");
	test_picture_scientific("light", 320, 480, 1, 1, "functions-inverse");
	test_appearance = KL_APPEARANCE_DARK;
	keiui_theme_set(KL_APPEARANCE_DARK, 0U);
	test_style.theme = kl_theme_default();
	test_picture_scientific("dark", 720, 540, 0, 0, "wide");
	test_picture_scientific("dark", 360, 540, 1, 1, "functions-inverse");
	test_appearance = KL_APPEARANCE_LIGHT;
	keiui_theme_set(KL_APPEARANCE_LIGHT, 0U);
	test_style.theme = kl_theme_default();
}

/* The Scientific keys, with the root of two roots typed. */
static void
test_picture_scientific(
	const char *look,
	int width,
	int height,
	int functions,
	int inverse,
	const char *what)
{
	char name[128];

	/* The Scientific window of the size. */
	test_start(width, height, 96U);
	test_view.wish.scientific = 1;
	test_view.wish.functions = functions;
	test_view.inverse = inverse;
	test_view.active = 1;
	test_type("8");
	(void)calc_engine_press(&test_engine, CALC_ROOT, 0U);
	test_type("2+S30");
	test_settle();
	sprintf(name, "%s-scientific-%s", look, what);
	test_write(name);
}

/* A held key, the focused key, the mouse over a key, and a message. */
static void
test_picture_marks(
	const char *look)
{
	const struct calc_key_place *place;
	char name[128];
	int i;

	/* A window to mark with a press, the mouse and the focus. */
	test_start(360, 540, 96U);
	test_view.active = 1;
	test_type("7+");
	test_settle();
	for (i = 0; i < test_view.layout.key_count; i++) {
		place = &test_view.layout.keys[i];
		if (place->key == CALC_KEY_5) {
			(void)calc_keypad_down(&test_view.keypad, &test_view.layout, 1, (double)(place->rect.x + 10),
			    (double)(place->rect.y + 10), test_now);
		}

		/* The mouse over "9". */
		if (place->key == CALC_KEY_9)
			test_view.keypad.hover = place->key;

		/* The focus on "=". */
		if (place->key == CALC_KEY_EQUALS)
			test_view.keypad.focus = place->key;
	}

	/* And a message. */
	calc_view_message(&test_view, "Not a calculation", test_now);
	test_frame();
	sprintf(name, "%s-marks", look);
	test_write(name);
}

/* One size's pictures. */
static void
test_picture_states(
	const char *look,
	int width,
	int height,
	unsigned scale)
{
	static const struct {
		const char *name;
		const char *keys;
	} states[] = {
		{"empty", ""},
		{"typing", "12.5*4+10"},
		{"answer", "12.5*4+10="},
		{"error", "1/0="},
		{"long", "1234567890123456789012345678901234="},
		{"factorial", "170!="},
		{"digits", "1/3="},
		{"nest", "S(2^0.5)+"}
	};
	char name[128];
	size_t i;

	/* Each state at this size. */
	for (i = 0; i < sizeof(states) / sizeof(states[0]); i++) {
		test_start(width, height, scale);
		test_view.active = 1;
		test_type(states[i].keys);
		test_settle();
		sprintf(name, "%s-%dx%d-%u-%s", look, width, height, scale, states[i].name);
		test_write(name);
	}

	/* 500 items. */
	test_start(width, height, scale);
	test_long();
	test_settle();
	sprintf(name, "%s-%dx%d-%u-full", look, width, height, scale);
	test_write(name);
}

/* Checks the size the answer is shown in: the largest of 44, 34 and 26 it fits in. */
static void
test_answer_sizes(void)
{
	static const struct {
		const char *keys;
		const char *expected;
		const char *raised;	/* Drawn small and high after it. */
	} rows[] = {
		{"60=", "60", ""},
		{"123456789=", "123,456,789", ""},
		{"12345678901=", "12,345,678,901", ""},
		{"1234567890123=", "1,234,567,890,123", ""},
		{"123456789012345=", "123,456,789,012,345", ""},
		{"1E999=", "1 \xc3\x97 10", "999"}
	};
	static const unsigned sizes[] = {44U, 34U, 26U};
	const struct test_drawn *drawn;
	const struct kl_rect *display;
	unsigned expected;
	unsigned seen;
	size_t i;
	size_t j;
	int width;
	int order;

	/* Each answer in turn. */
	seen = 0U;
	for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
		test_start(320, 480, 96U);
		test_type(rows[i].keys);
		test_settle();
		display = &test_view.layout.display;

		/* The size the words ask for in this font. */
		expected = 0U;
		for (j = 0; j < sizeof(sizes) / sizeof(sizes[0]); j++) {
			width = kl_text_width(&test_text, rows[i].expected, strlen(rows[i].expected), sizes[j], 1) +
			    kl_text_width(&test_text, rows[i].raised, strlen(rows[i].raised), (sizes[j] * 6U + 5U) / 10U, 1);
			if (width <= display->width - 32) {
				expected = sizes[j];
				seen |= 1U << j;
				break;
			}
		}

		/* The answer as it was drawn. */
		drawn = test_result();
		if (drawn == NULL) {
			test_expect(0, "no answer drawn");
			continue;
		}

		/* The answer and its size against the row. */
		order = strcmp(drawn->text, rows[i].expected);
		if (drawn->pixels != expected || order != 0)
			printf("%s: %u pixels, \"%s\"\n", rows[i].keys, drawn->pixels, drawn->text);

		/* Its size and weight. */
		test_expect(drawn->pixels == expected && drawn->bold != 0, "answer size");
		test_expect(strcmp(drawn->text, rows[i].expected) == 0, "answer text");
		test_expect(drawn->x >= display->x + 16, "answer inside");
		test_expect(test_right_of((int)(drawn - test_drawn)) <= display->x + display->width - 16, "answer inside");
	}

	/* Each of the three sizes was used. */
	test_expect(seen == 7U, "every size taken");

	/* An answer too long even small takes a power of ten and fewer digits. */
	test_start(160, 480, 96U);
	test_type("123456789012345=");
	test_settle();
	drawn = test_result();
	test_expect(drawn != NULL && strstr(drawn->text, "\xc3\x97 10") != NULL, "scientific");
	if (drawn != NULL) {
		test_expect(test_right_of((int)(drawn - test_drawn)) <=
		    test_view.layout.display.x + test_view.layout.display.width - 16, "scientific inside");
	}
}

/* Draws an answer with each language's signs in the narrowest window. */
static void
test_languages(void)
{
	static const char *const languages[] = {"en", "ja", "de", "es", "fr", "zh"};
	const struct test_drawn *drawn;
	const struct kl_rect *display;
	size_t i;

	/* The answer in each language. */
	for (i = 0; i < sizeof(languages) / sizeof(languages[0]); i++) {
		test_start(320, 480, 96U);
		test_view.locale = calc_locale_of(languages[i]);
		test_type("1234567.891=");
		test_settle();
		drawn = test_result();
		display = &test_view.layout.display;
		test_expect(drawn != NULL, "language answer");
		if (drawn != NULL) {
			test_expect(drawn->x >= display->x && drawn->x + drawn->width <= display->x + display->width - 16,
			    "language inside");
		}
	}
}

/* In each language, why there is no answer and what the window says fit a narrow window. */
static void
test_translations(void)
{
	static const char *const languages[] = {"ja", "de", "es", "fr", "zh"};
	static const struct {
		const char *keys;
		const char *words;
		const char *name;
	} failures[] = {
		{"1/0=", "Cannot divide by zero", "divide"},
		{"1+=", "Unfinished", "unfinished"}
	};
	static const char *const messages[] = {"Nothing to paste", "Not a calculation", "The history could not be saved"};
	char name[128];
	size_t language;
	size_t i;
	int error;

	/* The words of each language. */
	for (language = 0; language < sizeof(languages) / sizeof(languages[0]); language++) {
		error = kl_tr_open_directory("userland/desktop/locale", "calculator", languages[language]);
		test_expect(error == 0, "the catalog opens");
		for (i = 0; i < sizeof(failures) / sizeof(failures[0]); i++) {
			test_start(320, 480, 96U);
			test_view.locale = calc_locale_of(languages[language]);
			test_type(failures[i].keys);
			test_settle();
			test_words_inside(kl_tr(failures[i].words), languages[language]);
			sprintf(name, "tr-%s-%s", languages[language], failures[i].name);
			test_write(name);
		}

		/* Each message in turn. */
		for (i = 0; i < sizeof(messages) / sizeof(messages[0]); i++) {
			test_start(320, 480, 96U);
			test_view.locale = calc_locale_of(languages[language]);
			test_type("12+3");
			calc_view_message(&test_view, messages[i], test_now);
			test_frame();
			test_words_inside(kl_tr(messages[i]), languages[language]);
			sprintf(name, "tr-%s-message-%u", languages[language], (unsigned)i);
			test_write(name);
		}
	}

	/* The catalog is closed. */
	kl_tr_close();
}

/* The words are drawn, whole, inside the window. */
static void
test_words_inside(
	const char *words,
	const char *language)
{
	int found;
	int order;
	int i;

	/* Looks for the words among the texts drawn. */
	found = 0;
	for (i = 0; i < test_drawn_count; i++) {
		order = strcmp(test_drawn[i].text, words);
		if (order != 0)
			continue;

		/* Each drawing of them stays inside the window. */
		found = 1;
		if (test_drawn[i].x < 0 || test_drawn[i].x + test_drawn[i].width > test_width) {
			printf("%s: \"%s\" from %d, %d wide\n", language, words, test_drawn[i].x, test_drawn[i].width);
			test_expect(0, "words inside the window");
		}
	}

	/* At least one was drawn. */
	if (found == 0) {
		printf("%s: \"%s\" not drawn\n", language, words);
		test_expect(0, "words drawn");
	}
}

/* Checks how long expressions break into lines. */
static void
test_breaks(void)
{
	static const char *const expressions[] = {
		"123456+234567+345678+456789+567890+678901+789012+890123+901234",
		"12345678*(2+3)-sin(45)/sqrt(16)^2+pi*e-100%+5!",
		"1111111111111111111111111111111111111111111111111111111111111111111111111",
		"-1-2-3-4-5-6-7-8-9-1-2-3-4-5-6-7-8-9-1-2-3-4-5-6-7-8-9"
	};
	static const int widths[] = {320, 360, 640};
	size_t i;
	size_t j;
	struct calc_expression read;
	int taken;

	/* Each width and each expression. */
	for (j = 0; j < sizeof(widths) / sizeof(widths[0]); j++) {
		for (i = 0; i < sizeof(expressions) / sizeof(expressions[0]); i++) {
			test_start(widths[j], 540, 96U);
			calc_expression_clear(&read);
			taken = calc_paste_read(&read, expressions[i], strlen(expressions[i]), calc_locale_of("en"));
			if (taken == 0) {
				test_expect(0, "paste");
				continue;
			}

			/* Recalled into the calculator. */
			calc_engine_recall(&test_engine, &read, NUMBER_DEGREES);
			test_settle();
			test_break_check(expressions[i]);
		}
	}

	/* The longest expression there is. */
	test_start(320, 480, 96U);
	test_long();
	test_settle();
	test_break_check("500 items");
}

/* Checks the lines of the frame just drawn. */
static void
test_break_check(
	const char *what)
{
	const struct calc_expression *expression;
	const struct calc_locale *locale;
	char text[CALC_ANSWER_ROOM];
	int room;
	int line;
	int i;
	int first;
	int last;
	int width;
	int length;
	int start;
	int bad;

	/* The lines that the view broke the expression into. */
	expression = &test_engine.expression;
	locale = test_view.locale;
	room = test_view.layout.display.width - 32;
	bad = 0;
	test_expect(test_view.line_count >= 1 && test_view.lines[0] == 0 &&
	    test_view.lines[test_view.line_count] == expression->count, "lines cover");
	for (line = 0; line < test_view.line_count; line++) {
		first = test_view.lines[line];
		last = test_view.lines[line + 1];

		/*
		 * The width of the line: without the last item's trailing space
		 * and the first one's group mark, which ends the line before.
		 */
		width = 0;
		for (i = first; i < last; i++) {
			calc_format_item(expression, i, locale, text, sizeof(text));
			length = (int)strlen(text);
			if (i == last - 1 && last < expression->count && length > 0 && text[length - 1] == ' ')
				length--;

			/* A later line's first mark stands on the line before. */
			start = 0;
			if (i == first && first > 0 && text[0] == ',')
				start = 1;

			/* The item's width without what is not on the line. */
			width += kl_text_width(&test_text, text + start, (size_t)(length - start), 30U, 0);
		}

		/* The next item's mark ends the line. */
		if (last < expression->count) {
			calc_format_item(expression, last, locale, text, sizeof(text));
			if (text[0] == ',')
				width += kl_text_width(&test_text, ",", 1U, 30U, 0);
		}

		/* Only a single item may be wider than the room. */
		if (width > room && last - first > 1)
			bad = 1;

		/* A binary operator does not start a line. */
		if (first < last && line > 0) {
			calc_format_item(expression, first, locale, text, sizeof(text));
			if (text[0] == ' ')
				bad = 1;
		}

		/* A number that fits a line is not broken. */
		if (first > 0 && first < expression->count &&
		    expression->items[first].kind == CALC_DIGIT && expression->items[first - 1].kind == CALC_DIGIT) {
			start = first;
			while (start > 0 && expression->items[start - 1].kind == CALC_DIGIT)
				start--;

			/* The width of the whole number. */
			width = 0;
			for (i = start; i < expression->count && expression->items[i].kind == CALC_DIGIT; i++) {
				calc_format_item(expression, i, locale, text, sizeof(text));
				width += kl_text_width(&test_text, text, strlen(text), 30U, 0);
			}

			/* A number that fits a line is not split. */
			if (width <= room)
				bad = 1;
		}
	}

	/* Reports the break. */
	if (bad != 0) {
		printf("%s: %d lines\n", what, test_view.line_count);
		test_expect(0, "breaks");
	}
}

/* Superscript digits are drawn as small raised digits, in the expression and the answer. */
static void
test_raised(void)
{
	const struct test_drawn *digit;
	const struct test_drawn *raised;

	/* A square after a digit. */
	test_start(360, 540, 96U);
	test_type("3");
	calc_engine_press(&test_engine, CALC_SQUARE, 0U);
	test_settle();
	digit = test_find("3", 30U);
	raised = test_find("2", 18U);
	test_expect(digit != NULL && raised != NULL, "raised square");
	if (digit != NULL && raised != NULL) {
		test_expect(raised->baseline == digit->baseline - 10, "raised higher");
		test_expect(raised->x == digit->x + digit->width, "raised after");
	}

	/* The exponent of an answer is one run of one size. */
	test_start(360, 540, 96U);
	test_type("1E306=");
	test_settle();
	raised = test_find("306", 26U);
	test_expect(raised != NULL && raised->bold != 0, "raised exponent");
}

/* A number broken between lines keeps its group mark at the end of the line. */
static void
test_marks(void)
{
	int i;
	int j;
	int marks;
	int before;
	int order;

	/* A number too long for one line. */
	test_start(320, 480, 96U);
	test_type("1234567890123456789012345678901234567890");
	test_settle();
	marks = 0;
	for (i = 0; i < test_drawn_count; i++) {
		if (test_drawn[i].pixels != 30U || test_drawn[i].text[0] != ',')
			continue;

		/* Its text is compared. */
		order = strcmp(test_drawn[i].text, ",");
		if (order == 0)
			marks++;

		/* Nothing starts a line with a mark. */
		before = 0;
		for (j = 0; j < test_drawn_count; j++) {
			if (test_drawn[j].baseline == test_drawn[i].baseline && test_drawn[j].x < test_drawn[i].x)
				before = 1;
		}

		/* Each such mark has a digit before it on its line. */
		test_expect(before != 0, "mark starts a line");
	}

	/* And one line ends with a mark. */
	test_expect(test_view.line_count > 1 && marks > 0, "mark ends a line");
	test_break_check("one long number");
}

/* Moves the caret through the longest expression; its line is always shown. */
static void
test_caret_in_sight(void)
{
	const struct kl_rect *display;
	int caret;
	int bad;

	/* A long expression, the window active. */
	test_start(360, 540, 96U);
	test_long();
	test_view.active = 1;
	test_settle();
	display = &test_view.layout.display;
	bad = 0;
	for (caret = 0; caret <= test_engine.expression.count; caret++) {
		calc_engine_set_caret(&test_engine, caret);
		test_settle();
		if (test_caret_drawn == 0 || test_caret_y < (float)display->y ||
		    test_caret_y + test_caret_height > (float)(display->y + display->height - 14 - 34))
			bad++;
	}

	/* Reports how often. */
	if (bad != 0)
		printf("caret out of sight %d times\n", bad);

	/* The caret stayed in sight. */
	test_expect(bad == 0, "caret in sight");
}

/* Presses on the expression puts the caret at the nearest edge. */
static void
test_press(void)
{
	const struct test_drawn *first;
	const struct test_drawn *digit;
	int baseline;
	int y;
	int count;

	/* An expression to press in. */
	test_start(360, 540, 96U);
	test_view.active = 1;
	test_type("12+345");
	test_settle();
	count = test_engine.expression.count;
	first = test_find("1", 30U);
	digit = test_find("4", 30U);
	if (first == NULL || digit == NULL) {
		test_expect(0, "press: items drawn");
		return;
	}

	/* Just above the first item's baseline. */
	baseline = first->baseline;
	y = baseline - 10;

	/* Left of the line, then each side of an item's middle, then past the end. */
	test_click(test_view.layout.display.x + 20, y);
	test_expect(test_engine.expression.caret == 0, "press: line start");
	test_click(digit->x + digit->width / 2 - 2, y);
	test_expect(test_engine.expression.caret == 4, "press: left of middle");
	test_click(digit->x + digit->width / 2 + 2, y);
	test_expect(test_engine.expression.caret == 5, "press: right of middle");
	test_click(test_view.layout.display.x + test_view.layout.display.width - 2, y);
	test_expect(test_engine.expression.caret == count, "press: past the end");
	test_expect(test_view.changed != 0 || test_engine.expression.caret == count, "press: changed");

	/* After "=" a press lets the answer go. */
	test_type("=");
	test_settle();
	first = test_find("1", 20U);
	test_expect(first != NULL, "press: answered expression");
	if (first != NULL) {
		test_click(first->x - 4, first->baseline - 6);
		test_expect(test_engine.answered == 0 && test_engine.expression.caret == 0, "press: answer gone");
	}
}

/* The glass panels are the two cards. */
static void
test_panels(void)
{
	struct kl_glass_panel panels[4];
	const struct kl_rect *display;
	const struct kl_rect *keypad;
	size_t count;

	/* A glass window. */
	test_style.glass = 1;
	test_start(360, 540, 96U);
	test_settle();
	count = calc_view_panels(&test_view, panels, 4U);
	display = &test_view.layout.display;
	keypad = &test_view.layout.keypad;
	test_expect(count == 2U && test_view.gap == 8, "panels");
	test_expect(panels[0].x == display->x && panels[0].y == display->y && panels[0].width == display->width &&
	    panels[0].height == display->height && panels[0].radius == 16 && panels[0].kind == KL_GLASS_CARD, "display panel");
	test_expect(panels[1].x == keypad->x && panels[1].y == keypad->y && panels[1].width == keypad->width &&
	    panels[1].height == keypad->height, "keypad panel");
	test_expect(calc_view_panels(&test_view, panels, 1U) == 1U, "one panel");
	test_style.glass = 0;
}

/* The message shows for two seconds. */
static void
test_message(void)
{
	test_start(360, 540, 96U);
	test_expect(calc_view_wait(&test_view, test_now) == -1, "no message");
	calc_view_message(&test_view, "Not a calculation", test_now);
	test_expect(calc_view_wait(&test_view, test_now) == 2000, "message wait");
	test_frame();
	test_expect(test_find("Not a calculation", 0U) != NULL, "message drawn");
	test_now += 2100000U;
	test_frame();
	test_expect(test_find("Not a calculation", 0U) == NULL, "message gone");
	test_expect(calc_view_wait(&test_view, test_now) == -1, "no wait after");
}

/* Starts a calculator and a view of a size at a scale. */
static void
test_start(
	int width,
	int height,
	unsigned scale)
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
		printf("calculator-view-host-test: cannot start\n");
		exit(2);
	}

	/* An empty calculator in a window of the size. */
	calc_engine_init(&test_engine);
	test_width = width;
	test_height = height;
	test_scale = scale;
}

/* Types keys, "S" for sine, one at a time. */
static void
test_type(
	const char *keys)
{
	char one[2];
	size_t i;

	/* One key at a time. */
	one[1] = '\0';
	for (i = 0; keys[i] != '\0'; i++) {
		if (keys[i] == 'S') {
			calc_engine_press(&test_engine, CALC_SIN, 0U);
			continue;
		}

		/* 'E' is the exponent's mark. */
		if (keys[i] == 'E') {
			calc_engine_press(&test_engine, CALC_EXPONENT, 0U);
			continue;
		}

		/* Else the character is typed. */
		one[0] = keys[i];
		calc_input_text(&test_engine, one, 0);
	}
}

/* Fills the expression to its 500 items. */
static void
test_long(void)
{
	int i;

	/* Items enough to fill many lines. */
	for (i = 0; i < 125; i++)
		test_type("12+(");
}

/* Lays out and draws one frame. */
static void
test_frame(void)
{
	int pixel_width;
	int pixel_height;
	int error;

	/* The pixels of the canvas at the scale. */
	pixel_width = (int)((unsigned)test_width * test_scale / 96U);
	pixel_height = (int)((unsigned)test_height * test_scale / 96U);
	if ((long)pixel_width * (long)pixel_height > TEST_PIXELS_MAX) {
		printf("calculator-view-host-test: picture too large\n");
		exit(2);
	}

	/* In place of the one before. */
	kl_canvas_release(&test_canvas);
	error = kl_canvas_init(&test_canvas, test_pixels, (size_t)pixel_width, pixel_width, pixel_height);
	if (error != 0)
		exit(2);

	/* At the window's scale. */
	kl_canvas_set_scale(&test_canvas, test_scale);
	memset(test_pixels, 0, (size_t)pixel_width * (size_t)pixel_height * sizeof(test_pixels[0]));
	test_drawn_count = 0;
	test_caret_drawn = 0;
	test_now += 20000U;
	calc_view_layout(&test_view, &test_style, test_width, test_height);
	calc_view_draw(&test_view, test_ui, &test_style, &test_engine, test_now);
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

/* Clicks a point, in units, and draws the frames that answer it. */
static void
test_click(
	int x,
	int y)
{
	test_now += 500000U;
	kl_ui_pointer_motion(test_ui, (double)x, (double)y);
	kl_ui_pointer_button(test_ui, 1, test_now);
	kl_ui_pointer_button(test_ui, 0, test_now);
	test_frame();
	test_settle();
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

/* Finds the answer drawn: the bold text on the upper card. */
static const struct test_drawn *
test_result(void)
{
	const struct kl_rect *display;
	int i;

	/* The answer is the bold text on the upper card. */
	display = &test_view.layout.display;
	for (i = 0; i < test_drawn_count; i++) {
		if (test_drawn[i].bold != 0 && test_drawn[i].baseline < display->y + display->height)
			return &test_drawn[i];
	}

	/* None. */
	return NULL;
}

/* Tells where the texts drawn from one on, on its card, end. */
static int
test_right_of(
	int index)
{
	int right;
	int i;

	/* The end of the drawing, and of those after it of the same weight. */
	right = test_drawn[index].x + test_drawn[index].width;
	for (i = index + 1; i < test_drawn_count; i++) {
		if (test_drawn[i].bold != test_drawn[index].bold)
			break;

		/* The furthest right end counts. */
		if (test_drawn[i].x + test_drawn[i].width > right)
			right = test_drawn[i].x + test_drawn[i].width;
	}

	/* Succeeded: where the text ends. */
	return right;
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
