/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test: libkeiland's text of Hebrew and Arabic.  A string with such
 * text is drawn in the order it is read, its letters in their joined forms,
 * and kl_text_place and kl_text_spans say where its bytes stand.  What is
 * drawn is compared with the same characters drawn one by one from the left.
 *
 * libkeiland's text.c, canvas.c and libtruetype are compiled unchanged; only
 * kl_tr_language and kl_color_glyph are stubbed.
 */

#include <keiland/keiland.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct kl_color_image;

/* The size the text is set at, and the canvas's size. */
#define SIZE		24U
#define CANVAS_W	640
#define CANVAS_H	48

static uint32_t pixels[CANVAS_W * CANVAS_H];
static uint32_t wanted[CANVAS_W * CANVAS_H];
static int failures;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			printf("FAIL line %d: %s\n", __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

/* The stubs text.c takes from the translation and picture layers. */
const char *
kl_tr_language(void)
{
	return "en";
}

int
kl_color_glyph(
	struct truetype_face *face,
	unsigned glyph,
	unsigned size,
	struct kl_color_image *out)
{
	(void)face;
	(void)glyph;
	(void)size;
	(void)out;
	return -1;
}

/* The width of a whole string. */
static int
width_of(
	struct kl_text *text,
	const char *string)
{
	return kl_text_width(text, string, strlen(string), SIZE, 0);
}

/* Draws a string, and the same as pieces of one character or of left-to-right text, from the left; they must be one picture. */
static void
check_drawn(
	struct kl_text *text,
	const char *string,
	const char *const *pieces,
	int line)
{
	struct kl_canvas canvas;
	int drawn;
	int pen;
	int same;

	memset(wanted, 0, sizeof(wanted));
	CHECK(kl_canvas_init(&canvas, wanted, CANVAS_W, CANVAS_W, CANVAS_H) == 0);
	pen = 0;
	while (*pieces != NULL) {
		pen += kl_text_draw(text, &canvas, 4 + pen, 32, *pieces, strlen(*pieces), SIZE, 0, 0xffffffffU);
		pieces++;
	}
	kl_canvas_release(&canvas);

	memset(pixels, 0, sizeof(pixels));
	CHECK(kl_canvas_init(&canvas, pixels, CANVAS_W, CANVAS_W, CANVAS_H) == 0);
	drawn = kl_text_draw(text, &canvas, 4, 32, string, strlen(string), SIZE, 0, 0xffffffffU);
	kl_canvas_release(&canvas);
	same = memcmp(pixels, wanted, sizeof(pixels)) == 0;

	/* On a canvas of twice the scale, text of half the size is the same picture. */
	memset(wanted, 0, sizeof(wanted));
	CHECK(kl_canvas_init(&canvas, wanted, CANVAS_W, CANVAS_W, CANVAS_H) == 0);
	canvas.scale = KL_SCALE_BASE * 2U;
	(void)kl_text_draw(text, &canvas, 2, 16, string, strlen(string), SIZE / 2U, 0, 0xffffffffU);
	kl_canvas_release(&canvas);
	CHECK(memcmp(pixels, wanted, sizeof(pixels)) == 0);
	if (!same || drawn != pen || drawn != width_of(text, string)) {
		printf("FAIL line %d: \"%s\" same %d, drawn %d, pieces %d, width %d\n", line, string, same, drawn, pen, width_of(text, string));
		failures++;
	}
}

#define DRAWN(string, ...) \
	do { \
		static const char *const pieces[] = { __VA_ARGS__, NULL }; \
		check_drawn(text, string, pieces, __LINE__); \
	} while (0)

/* The order of the characters, the mirrored brackets and the numbers. */
static void
check_order(
	struct kl_text *text)
{
	DRAWN("אבג", "ג", "ב", "א");
	DRAWN("abc אב def", "abc ", "ב", "א", " def");
	DRAWN("אב.txt", "txt", ".", "ב", "א");
	DRAWN("אב (abc).pdf", "pdf", ".", "(", "abc", ")", " ", "ב", "א");
	DRAWN("אב 12.5%", "12.5%", " ", "ב", "א");
	DRAWN("אב!", "!", "ב", "א");
	DRAWN("3 אב 4", "4", " ", "ב", "א", " ", "3");

	/* A mark of a direction is not seen. */
	DRAWN("\u200eabc\u200f", "abc");
}

/* The joined forms of Arabic letters, and the ligature of lam and alef. */
static void
check_forms(
	struct kl_text *text)
{
	DRAWN("سلام", "\ufee1", "\ufefc", "\ufeb3");
	DRAWN("كتاب", "\ufe8f", "\ufe8e", "\ufe98", "\ufedb");
	DRAWN("file كتاب 2", "file ", "2", " ", "\ufe8f", "\ufe8e", "\ufe98", "\ufedb");
	CHECK(width_of(text, "كَتَب") == width_of(text, "كتب"));
}

/* The places of a caret and the parts of a selection. */
static void
check_places(
	struct kl_text *text)
{
	static const char mixed[] = "abc אב def";
	static const char hebrew[] = "אב";
	static const char lam_alef[] = "لا";
	struct kl_text_span spans[KL_TEXT_SPANS];
	unsigned count;
	int start;
	int bet;
	int alef;

	/* In left-to-right text the Hebrew word runs from its right. */
	start = width_of(text, "abc ");
	bet = width_of(text, "ב");
	alef = width_of(text, "א");
	CHECK(kl_text_place(text, mixed, strlen(mixed), 2U, SIZE, 0) == width_of(text, "ab"));
	CHECK(kl_text_place(text, mixed, strlen(mixed), 4U, SIZE, 0) == start);
	CHECK(kl_text_place(text, mixed, strlen(mixed), 6U, SIZE, 0) == start + bet);
	CHECK(kl_text_place(text, mixed, strlen(mixed), 8U, SIZE, 0) == start + bet + alef);
	CHECK(kl_text_place(text, mixed, strlen(mixed), strlen(mixed), SIZE, 0) == width_of(text, mixed));

	/* A Hebrew line starts at its right end. */
	CHECK(kl_text_place(text, hebrew, 4U, 0U, SIZE, 0) == bet + alef);
	CHECK(kl_text_place(text, hebrew, 4U, 2U, SIZE, 0) == bet);
	CHECK(kl_text_place(text, hebrew, 4U, 4U, SIZE, 0) == 0);

	/* Between a lam and its alef, the middle of their glyph. */
	CHECK(kl_text_place(text, lam_alef, 4U, 2U, SIZE, 0) == width_of(text, lam_alef) - width_of(text, lam_alef) / 2);

	/* A selection from the c to the alef shows as two parts, one of the whole as one. */
	count = kl_text_spans(text, mixed, strlen(mixed), 2U, 6U, SIZE, 0, spans);
	CHECK(count == 2U);
	CHECK(spans[0].left == width_of(text, "ab") && spans[0].right == start);
	CHECK(spans[1].left == start + bet && spans[1].right == start + bet + alef);
	count = kl_text_spans(text, mixed, strlen(mixed), 0U, strlen(mixed), SIZE, 0, spans);
	CHECK(count == 1U && spans[0].left == 0 && spans[0].right == width_of(text, mixed));
	CHECK(kl_text_spans(text, mixed, strlen(mixed), 3U, 3U, SIZE, 0, spans) == 0U);

	/* Left-to-right text is measured as its starts are. */
	count = kl_text_spans(text, "abcdef", 6U, 1U, 4U, SIZE, 0, spans);
	CHECK(count == 1U && spans[0].left == width_of(text, "a") && spans[0].right == width_of(text, "abcd"));
	CHECK(kl_text_place(text, "abcdef", 6U, 4U, SIZE, 0) == width_of(text, "abcd"));
}

/* A cut string fits its room, and a line ends between words and never between a lam and its alef. */
static void
check_cut(
	struct kl_text *text)
{
	static const char words[] = "كتاب جديد للمدرسة";
	static const char ligatures[] = "لالالالا";
	char out[64];
	size_t length;
	size_t broken;
	int room;

	for (room = width_of(text, "…"); room < width_of(text, words); room++) {
		length = kl_text_fit(text, words, SIZE, 0, room, out, sizeof(out));
		CHECK(length == strlen(out));
		CHECK(kl_text_width(text, out, length, SIZE, 0) <= room);
	}
	CHECK(kl_text_break(text, words, SIZE, 0, width_of(text, "كتاب جد")) == strlen("كتاب "));
	for (room = 1; room < width_of(text, ligatures); room++) {
		broken = kl_text_break(text, ligatures, SIZE, 0, room);
		CHECK(broken % 4U == 0U);
	}
}

int
main(void)
{
	static const char many[] = "a א b ב c ג ";
	struct kl_canvas canvas;
	struct kl_text text;
	char string[1024];
	int error;
	int index;

	error = kl_text_open(&text, KEILAND_DATADIR "/fonts/keiland.ttf", KEILAND_DATADIR "/fonts/keiland-fallback.ttf");
	if (error != 0) {
		printf("FAIL (font: %d)\n", error);
		return 1;
	}
	check_order(&text);
	check_forms(&text);
	check_places(&text);
	check_cut(&text);

	/* More runs than there is room for are still drawn whole. */
	string[0] = '\0';
	for (index = 0; index < 50; index++)
		strcat(string, many);
	CHECK(kl_canvas_init(&canvas, pixels, CANVAS_W, CANVAS_W, CANVAS_H) == 0);
	CHECK(kl_text_draw(&text, &canvas, 0, 32, string, strlen(string), SIZE, 0, 0xffffffffU) == width_of(&text, string));
	kl_canvas_release(&canvas);
	kl_text_close(&text);

	if (failures != 0) {
		printf("FAIL (%d checks)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
