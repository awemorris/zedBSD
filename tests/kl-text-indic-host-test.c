/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test: libkeiland's text of an Indic syllable whose vowel
 * sign is drawn before its consonant, a Thai or Lao tone mark over a vowel
 * mark, and UTF-8 cut off at the end of a buffer
 * that has no NUL after it (ASan catches a read past the end).
 *
 * libkeiland's text.c, canvas.c and libtruetype are compiled unchanged;
 * only kl_tr_language and kl_color_glyph are stubbed.
 */

#include <keiland/keiland.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct kl_color_image;

/* The characters of the syllables, as UTF-8. */
#define BENGALI_KA	"\xe0\xa6\x95"
#define BENGALI_AA	"\xe0\xa6\xbe"
#define BENGALI_E	"\xe0\xa7\x87"
#define BENGALI_O	"\xe0\xa7\x8b"
#define BENGALI_KO	BENGALI_KA BENGALI_O
#define DEVANAGARI_KI	"\xe0\xa4\x95\xe0\xa4\xbf"
#define TAMIL_KA	"\xe0\xae\x95"
#define TAMIL_O		"\xe0\xaf\x8a"
#define TAMIL_PARTS	"\xe0\xaf\x86" TAMIL_KA "\xe0\xae\xbe"
#define SINHALA_KA	"\xe0\xb6\x9a"
#define SINHALA_OO	"\xe0\xb7\x9d"
#define SINHALA_PARTS	"\xe0\xb7\x99" SINHALA_KA "\xe0\xb7\x8f\xe0\xb7\x8a"
#define REPLACEMENT	"\xef\xbf\xbd"

/* The size the text is set at. */
#define SIZE		40U

/* The canvas's size. */
#define CANVAS_W	640
#define CANVAS_H	64

/* A character cut off: its bytes and how many of them the buffer keeps. */
struct cut {
	const char *bytes;
	size_t kept;
};

/* A whole character at the end of a buffer: its bytes, their count and its code point. */
struct whole {
	const char *bytes;
	size_t length;
	uint32_t codepoint;
};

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
	unsigned pixels,
	struct kl_color_image *out)
{
	(void)face;
	(void)glyph;
	(void)pixels;
	(void)out;
	return -1;
}

static int failures;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			printf("FAIL line %d: %s\n", __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

static uint32_t pixels[CANVAS_W * CANVAS_H];

/* The width of a whole string. */
static int
width_of(
	struct kl_text *text,
	const char *string)
{
	return kl_text_width(text, string, strlen(string), SIZE, 0);
}

/* A syllable is as wide as the glyphs drawn, kept whole by a cut, and drawn as far as it is measured. */
static void
check_order(
	struct kl_text *text)
{
	static const char four[] = BENGALI_KO BENGALI_KO BENGALI_KO BENGALI_KO;
	static const char mixed[] = "ab " BENGALI_KO " " DEVANAGARI_KI " " BENGALI_KO;
	struct kl_canvas canvas;
	char out[64];
	size_t length;
	int ko;
	int ka;
	int parts;
	int ellipsis;
	int room;
	int drawn;
	int same;

	/* The sign on both sides: the glyph before, the consonant and the glyph after. */
	ko = width_of(text, BENGALI_KO);
	ka = width_of(text, BENGALI_KA);
	parts = width_of(text, BENGALI_E) + ka + width_of(text, BENGALI_AA);
	CHECK(ka > 0);
	CHECK(ko == parts);

	/* The two glyphs of the characters as written are another width, so the check above tells them apart. */
	CHECK(ko != ka + width_of(text, BENGALI_O));

	/* Room for two syllables, the ellipsis and the third consonant: the third syllable is cut whole. */
	ellipsis = width_of(text, "\xe2\x80\xa6");
	room = ko * 2 + ellipsis + ka;
	CHECK(width_of(text, four) > room);
	length = kl_text_fit(text, four, SIZE, 0, room, out, sizeof(out));
	CHECK(length == 15U);
	CHECK(memcmp(out, four, 12U) == 0);
	same = memcmp(out + 12, "\xe2\x80\xa6", 3U) == 0 || memcmp(out + 12, "...", 3U) == 0;
	CHECK(same);

	/* Drawing moves the pen as far as the string is wide. */
	CHECK(kl_canvas_init(&canvas, pixels, CANVAS_W, CANVAS_W, CANVAS_H) == 0);
	drawn = kl_text_draw(text, &canvas, 2, 48, mixed, strlen(mixed), SIZE, 0, 0xff000000U);
	CHECK(drawn == width_of(text, mixed));
	kl_canvas_release(&canvas);
}

/* The other scripts: a sign on both sides is as wide as its parts, and a cut and a line keep it with its consonant. */
static void
check_scripts(
	struct kl_text *text)
{
	static const char tamil[] = TAMIL_KA TAMIL_O TAMIL_KA TAMIL_O;
	static const char sinhala[] = SINHALA_KA SINHALA_OO SINHALA_KA SINHALA_OO;
	int room;

	/* The characters are drawn from their fonts, and the syllables as their parts in the order drawn. */
	CHECK(width_of(text, TAMIL_KA) != width_of(text, "\xe1\x9e\x80"));
	CHECK(width_of(text, SINHALA_KA) != width_of(text, "\xe1\x9e\x80"));
	CHECK(width_of(text, TAMIL_KA TAMIL_O) == width_of(text, TAMIL_PARTS));
	CHECK(width_of(text, SINHALA_KA SINHALA_OO) == width_of(text, SINHALA_PARTS));

	/* Room for one syllable and the consonant of the next: the next goes whole to the next line. */
	room = width_of(text, TAMIL_KA TAMIL_O TAMIL_KA);
	CHECK(kl_text_break(text, tamil, SIZE, 0, room) == 6U);
	room = width_of(text, SINHALA_KA SINHALA_OO SINHALA_KA);
	CHECK(kl_text_break(text, sinhala, SIZE, 0, room) == 6U);
}

/* The first row of the canvas with ink once a string is drawn on an empty one, or -1. */
static int
ink_top(
	struct kl_text *text,
	const char *string)
{
	struct kl_canvas canvas;
	int at;

	memset(pixels, 0, sizeof(pixels));
	CHECK(kl_canvas_init(&canvas, pixels, CANVAS_W, CANVAS_W, CANVAS_H) == 0);
	(void)kl_text_draw(text, &canvas, 8, 56, string, strlen(string), SIZE, 0, 0xffffffffU);
	kl_canvas_release(&canvas);
	for (at = 0; at < CANVAS_W * CANVAS_H; at++) {
		if ((pixels[at] & 0xffU) > 0x60U)
			return at / CANVAS_W;
	}
	return -1;
}

/* A tone mark is raised over a vowel mark (by about 0.24 of the size in Thai, 0.31 in Lao), and only over one. */
static void
check_tone(
	struct kl_text *text)
{
	static const char thai[] = "\xe0\xb8\x97\xe0\xb8\xb5\xe0\xb9\x88";
	static const char thai_alone[] = "\xe0\xb8\x97\xe0\xb9\x88";
	static const char thai_am[] = "\xe0\xb8\x97\xe0\xb9\x88\xe0\xb8\xb3";
	static const char thai_aa[] = "\xe0\xb8\x97\xe0\xb9\x88\xe0\xb8\xb2";
	static const char thai_below[] = "\xe0\xb8\x97\xe0\xb8\xb9\xe0\xb9\x88";
	static const char lao[] = "\xe0\xba\x97\xe0\xba\xb5\xe0\xbb\x88";
	static const char lao_alone[] = "\xe0\xba\x97\xe0\xbb\x88";
	int alone;
	int raised;

	/* Over the long i, and over the ring of the am written after it. */
	alone = ink_top(text, thai_alone);
	raised = alone - ink_top(text, thai);
	CHECK(raised >= 8 && raised <= 12);
	raised = alone - ink_top(text, thai_am);
	CHECK(raised >= 8 && raised <= 12);

	/* Not over a vowel that leaves the room above free; the mark drawn alone again is not the raised one. */
	CHECK(ink_top(text, thai_aa) == alone);
	CHECK(ink_top(text, thai_below) == alone);
	CHECK(ink_top(text, thai_alone) == alone);

	/* The same in Lao. */
	raised = ink_top(text, lao_alone) - ink_top(text, lao);
	CHECK(raised >= 9 && raised <= 15);

	/* The marks take no room, raised or not. */
	CHECK(width_of(text, thai) == width_of(text, "\xe0\xb8\x97"));
}

/* A cut string ends between syllables, never between a consonant and a sign after it. */
static void
check_fit(
	struct kl_text *text)
{
	static const char kaa[] = BENGALI_KA BENGALI_AA BENGALI_KA BENGALI_AA BENGALI_KA BENGALI_AA BENGALI_KA BENGALI_AA;
	char out[64];
	size_t length;
	int ellipsis;
	int room;

	/* Room for the first syllable, the ellipsis and the second consonant: the second goes whole. */
	ellipsis = width_of(text, "\xe2\x80\xa6");
	room = width_of(text, BENGALI_KA BENGALI_AA) + ellipsis + width_of(text, BENGALI_KA);
	CHECK(width_of(text, kaa) > room);
	length = kl_text_fit(text, kaa, SIZE, 0, room, out, sizeof(out));
	CHECK(length == 9U);
	CHECK(memcmp(out, kaa, 6U) == 0);
}

/* A line breaks between syllables, never between a consonant and its signs. */
static void
check_break(
	struct kl_text *text)
{
	static const char kaa[] = BENGALI_KA BENGALI_AA BENGALI_KA BENGALI_AA BENGALI_KA BENGALI_AA;
	static const char ki[] = DEVANAGARI_KI DEVANAGARI_KI;
	int room;

	/* Room for the first syllable and the consonant of the second: the second moves whole to the next line. */
	room = width_of(text, BENGALI_KA BENGALI_AA) + width_of(text, BENGALI_KA);
	CHECK(kl_text_break(text, kaa, SIZE, 0, room) == 6U);
	room = width_of(text, DEVANAGARI_KI) + width_of(text, "\xe0\xa4\x95");
	CHECK(kl_text_break(text, ki, SIZE, 0, room) == 6U);

	/* A width too small for the first syllable gives it whole. */
	CHECK(kl_text_break(text, kaa, SIZE, 0, 1) == 6U);
	CHECK(kl_text_break(text, "abc", SIZE, 0, 1) == 1U);

	/* A full stop, or a small kana with the mark after it, does not start a line: the character before goes with it. */
	room = width_of(text, "かきくけ");
	CHECK(kl_text_break(text, "かきくけこ", SIZE, 0, room) == 12U);
	CHECK(kl_text_break(text, "かきくけ。", SIZE, 0, room) == 9U);
	CHECK(kl_text_break(text, "かきくしゃー", SIZE, 0, width_of(text, "かきくしゃ")) == 9U);

	/* A line fills up after a space when Chinese or Japanese goes on; a word of letters stays whole, with the punctuation before it. */
	room = width_of(text, "かき abc かきくけ");
	CHECK(kl_text_break(text, "かき abc かきくけこ", SIZE, 0, room) == strlen("かき abc かきくけ"));
	CHECK(kl_text_break(text, "かきくけabcdef", SIZE, 0, width_of(text, "かきくけabc")) == strlen("かきくけ"));
	CHECK(kl_text_break(text, "かきくけ)abcdef", SIZE, 0, width_of(text, "かきくけ)abc")) == strlen("かきく"));
	CHECK(kl_text_break(text, "abc def ghi", SIZE, 0, width_of(text, "abc def g")) == strlen("abc def "));

	/* Such characters alone still break where they fit. */
	CHECK(kl_text_break(text, "。。。。。", SIZE, 0, width_of(text, "。。")) == 6U);
}

/* A character that ends where the buffer ends is read. */
static void
check_whole(void)
{
	static const struct whole wholes[] = {
		{ "\xc3\xa9", 2U, 0x00e9U },
		{ BENGALI_KA, 3U, 0x0995U },
		{ "\xf0\x9f\x98\x80", 4U, 0x1f600U }
	};
	uint32_t codepoint;
	char *buffer;
	size_t index;
	size_t at;

	/* Each in a buffer of exactly its length. */
	for (at = 0; at < sizeof(wholes) / sizeof(wholes[0]); at++) {
		buffer = malloc(wholes[at].length);
		if (buffer == NULL)
			abort();
		memcpy(buffer, wholes[at].bytes, wholes[at].length);
		index = 0;
		codepoint = kl_utf8_next(buffer, wholes[at].length, &index);
		CHECK(codepoint == wholes[at].codepoint);
		CHECK(index == wholes[at].length);
		free(buffer);
	}
}

/*
 * A character cut off by the end of a buffer without a NUL: every byte left of
 * it is U+FFFD, read alone and after a consonant (whose syllable is looked for
 * in the characters after it), and nothing past the buffer is read.
 */
static void
check_cut(
	struct kl_text *text)
{
	static const struct cut cuts[] = {
		{ "\xc3\xa9", 1U },
		{ BENGALI_KA, 1U },
		{ BENGALI_KA, 2U },
		{ "\xf0\x9f\x98\x80", 1U },
		{ "\xf0\x9f\x98\x80", 2U },
		{ "\xf0\x9f\x98\x80", 3U }
	};
	struct kl_canvas canvas;
	uint32_t codepoint;
	char *buffer;
	size_t index;
	size_t length;
	size_t calls;
	size_t at;
	int expected;
	int drawn;

	CHECK(kl_canvas_init(&canvas, pixels, CANVAS_W, CANVAS_W, CANVAS_H) == 0);
	for (at = 0; at < sizeof(cuts) / sizeof(cuts[0]); at++) {
		/* The bytes left alone. */
		buffer = malloc(cuts[at].kept);
		if (buffer == NULL)
			abort();
		memcpy(buffer, cuts[at].bytes, cuts[at].kept);
		index = 0;
		for (calls = 0; index < cuts[at].kept; calls++) {
			codepoint = kl_utf8_next(buffer, cuts[at].kept, &index);
			CHECK(codepoint == 0xfffdU);
		}
		CHECK(calls == cuts[at].kept);
		CHECK(index == cuts[at].kept);
		free(buffer);

		/* After a consonant, measured and drawn. */
		length = 3U + cuts[at].kept;
		buffer = malloc(length);
		if (buffer == NULL)
			abort();
		memcpy(buffer, BENGALI_KA, 3U);
		memcpy(buffer + 3, cuts[at].bytes, cuts[at].kept);
		expected = width_of(text, BENGALI_KA) + (int)cuts[at].kept * width_of(text, REPLACEMENT);
		CHECK(kl_text_width(text, buffer, length, SIZE, 0) == expected);
		drawn = kl_text_draw(text, &canvas, 2, 48, buffer, length, SIZE, 0, 0xff000000U);
		CHECK(drawn == expected);
		free(buffer);
	}
	kl_canvas_release(&canvas);
}

int
main(void)
{
	struct kl_text text;
	int error;

	/* The interface's fonts; the scripts' fonts open when a character needs them. */
	error = kl_text_open(&text, KEILAND_DATADIR "/fonts/keiland.ttf", KEILAND_DATADIR "/fonts/keiland-fallback.ttf");
	if (error != 0) {
		printf("FAIL (font: %d)\n", error);
		return 1;
	}

	check_order(&text);
	check_scripts(&text);
	check_tone(&text);
	check_fit(&text);
	check_break(&text);
	check_whole();
	check_cut(&text);
	kl_text_close(&text);

	if (failures != 0) {
		printf("FAIL (%d checks)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
