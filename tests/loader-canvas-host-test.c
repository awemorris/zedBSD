/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the loader menu's fonts and drawing: the font tables,
 * the reading of UTF-8, the scaling of the glyphs, the widths of text, the
 * edges of the canvas, and sample screens written as PPM files.
 *
 *   loader-canvas-host-test PICTURE-DIRECTORY
 */

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bootloader/common/canvas.h"
#include "bootloader/common/menu-font.h"

/* The tables are compiled into this file, so that the sizes of their bits are known here. */
#include "bootloader/common/menu-font-data.c"

/* What the guard area around the canvas holds, and what must still be there after drawing. */
#define SENTINEL	0xa5c3a5c3U

/* The guard rows above and below the canvas, and the guard points right of each row. */
#define GUARD_ROWS	16U
#define GUARD_RIGHT	8U

/* The screen colours of the sample pictures, from the mock. */
#define BACKGROUND	0x000000U
#define INK		0xedf1f6U
#define SOFT		0x98a4b5U
#define ACCENT		0x2f6fb7U
#define SELECTED_DETAIL	0xe3eefbU
#define BOX_EDGE	0x2b323dU
#define LINE_GROUND	0x161b23U

/* The number of failed checks so far. */
static unsigned failures;

static void check(int holds, const char *what);
static void test_tables(void);
static void test_table(const struct zbl_font *font, size_t bits_size, unsigned count, const char *name);
static void test_decode(void);
static void check_decode(const char *text, size_t length, size_t used, uint32_t character, const char *what);
static void test_ink(void);
static double glyph_ink(const struct zbl_font *font, uint32_t character);
static void test_widths(void);
static void test_edges(void);
static void draw_everything(struct zbl_canvas *canvas);
static unsigned changed_outside(const uint32_t *buffer, uint32_t width, uint32_t height, int left, int top, int right, int bottom);
static void test_shapes(void);
static void test_pictures(const char *directory);
static void draw_screen(struct zbl_canvas *canvas);
static void draw_text(struct zbl_canvas *canvas, const struct zbl_font *font, int pixels, int left, int top, int line_height, uint32_t color, const char *text);
static int text_width(const struct zbl_font *font, int pixels, const char *text);
static void write_picture(const char *directory, const struct zbl_canvas *canvas);

/*
 * Runs every check and writes the sample pictures.
 */
int
main(
	int argc,
	char **argv)
{
	/* Refuses a command line without the directory the pictures go to. */
	if (argc != 2) {
		fprintf(stderr, "usage: loader-canvas-host-test PICTURE-DIRECTORY\n");
		return 2;
	}

	test_tables();
	test_decode();
	test_ink();
	test_widths();
	test_edges();
	test_shapes();
	test_pictures(argv[1]);

	/* Reports the outcome of every check. */
	if (failures != 0U) {
		printf("FAIL: %u checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("all checks held\n");
	return 0;
}

/* Counts and names a check that did not hold. */
static void
check(
	int holds,
	const char *what)
{
	/* Nothing is said about a check that held. */
	if (holds)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/* (a) The tables hold the characters and the measures they should. */
static void
test_tables(void)
{
	const struct zbl_font_glyph *glyph;
	unsigned index;

	test_table(&zbl_font_regular, sizeof(regular_bits), 98U, "regular");
	test_table(&zbl_font_bold, sizeof(bold_bits), 95U, "bold");
	test_table(&zbl_font_mono, sizeof(mono_bits), 95U, "mono");

	/* The three sizes and the vertical measures of each. */
	check(zbl_font_regular.em == 64 && zbl_font_regular.ascent == 52 && zbl_font_regular.descent == -13, "the measures of the regular face");
	check(zbl_font_bold.em == 40 && zbl_font_bold.ascent == 32 && zbl_font_bold.descent == -9, "the measures of the bold face");
	check(zbl_font_mono.em == 48 && zbl_font_mono.ascent == 39 && zbl_font_mono.descent == -10, "the measures of the mono face");

	/* The letter M of the regular face, whose box's top is above the baseline. */
	glyph = zbl_font_find(&zbl_font_regular, 'M');
	check(glyph != NULL && glyph->top == 43 && glyph->height == 44 && glyph->advance == 554, "the box of the regular M");

	/* Every character of the mono face moves the pen by the same amount. */
	for (index = 1U; index < zbl_font_mono.count; index++)
		check(zbl_font_mono.glyphs[index].advance == zbl_font_mono.glyphs[0].advance, "a mono advance differs");

	/* Characters the faces hold and characters they do not. */
	check(zbl_font_find(&zbl_font_regular, 0x2013U) != NULL, "the regular face has the dash");
	check(zbl_font_find(&zbl_font_regular, 0x201cU) != NULL, "the regular face has the left quotation mark");
	check(zbl_font_find(&zbl_font_regular, 0x201dU) != NULL, "the regular face has the right quotation mark");
	check(zbl_font_find(&zbl_font_bold, 0x2013U) == NULL, "the bold face has no dash");
	check(zbl_font_find(&zbl_font_mono, 0x201cU) == NULL, "the mono face has no quotation mark");
	check(zbl_font_find(&zbl_font_regular, 0x1fU) == NULL, "a control character is not held");
	check(zbl_font_find(&zbl_font_regular, 0x3042U) == NULL, "a Japanese character is not held");
	check(zbl_font_find(&zbl_font_regular, 0x1f600U) == NULL, "a character past 16 bits is not held");
	check(zbl_font_find(&zbl_font_regular, 0x10020U) == NULL, "a character past 16 bits is not taken for a space");
}

/* One table: the count, the order, the bits of every character inside the array, and finding each. */
static void
test_table(
	const struct zbl_font *font,
	size_t bits_size,
	unsigned count,
	const char *name)
{
	const struct zbl_font_glyph *glyph;
	size_t end;
	unsigned index;

	/* The number of characters. */
	if (font->count != count) {
		printf("FAIL: the %s face holds %u characters, not %u\n", name, (unsigned)font->count, count);
		failures++;
		return;
	}

	/* Each character in turn. */
	for (index = 0U; index < font->count; index++) {
		glyph = &font->glyphs[index];
		if (index > 0U)
			check(glyph->character > font->glyphs[index - 1U].character, "the characters are not in order");
		end = (size_t)glyph->offset + (size_t)((glyph->width + 1U) / 2U) * glyph->height;
		check(end <= bits_size, "a character's bits reach past the array");
		check(zbl_font_find(font, glyph->character) == glyph, "a character is not found");
	}
}

/* (b) UTF-8 is read, and broken sequences give one '?' for each byte. */
static void
test_decode(void)
{
	static const char tails[] = "\x80\xbf\x41";
	uint32_t character;
	char text[4];
	size_t used;
	unsigned first;
	unsigned tail;
	size_t length;

	check_decode("A", 1U, 1U, 'A', "ASCII");
	check_decode("\xc2\xa9", 2U, 2U, 0xa9U, "two bytes");
	check_decode("\xe2\x80\x93", 3U, 3U, 0x2013U, "three bytes");
	check_decode("\xf0\x9f\x98\x80", 4U, 4U, 0x1f600U, "four bytes");
	check_decode("\xe2\x80", 2U, 1U, '?', "a sequence cut off");
	check_decode("\xe2", 1U, 1U, '?', "a lead byte alone");
	check_decode("\xe2\x41\x93", 3U, 1U, '?', "a sequence broken in the middle");
	check_decode("\x80", 1U, 1U, '?', "a continuation byte alone");
	check_decode("\xc0\xaf", 2U, 1U, '?', "a long form of two bytes");
	check_decode("\xe0\x80\xaf", 3U, 1U, '?', "a long form of three bytes");
	check_decode("\xf0\x80\x80\xaf", 4U, 1U, '?', "a long form of four bytes");
	check_decode("\xed\xa0\x80", 3U, 1U, '?', "a surrogate");
	check_decode("\xf4\x90\x80\x80", 4U, 1U, '?', "past the last character");
	check_decode("\xff", 1U, 1U, '?', "a byte no sequence holds");

	/* Every first byte with every tail takes at least one byte and no more than there are. */
	for (first = 0U; first < 256U; first++) {
		for (tail = 0U; tail < 3U; tail++) {
			text[0] = (char)first;
			text[1] = tails[tail];
			text[2] = tails[tail];
			text[3] = tails[tail];
			for (length = 1U; length <= 4U; length++) {
				used = zbl_font_decode(text, length, &character);
				check(used >= 1U && used <= length, "a byte is not passed, or too many are");
			}
		}
	}

	/* Nothing left takes nothing. */
	used = zbl_font_decode("", 0U, &character);
	check(used == 0U, "an empty text takes a byte");
}

/* Reads one character and compares what it takes and gives. */
static void
check_decode(
	const char *text,
	size_t length,
	size_t used,
	uint32_t character,
	const char *what)
{
	uint32_t got;
	size_t taken;

	got = 0U;
	taken = zbl_font_decode(text, length, &got);
	if (taken != used || got != character) {
		printf("FAIL: reading %s: took %u of U+%04X, expected %u of U+%04X\n",
			what, (unsigned)taken, (unsigned)got, (unsigned)used, (unsigned)character);
		failures++;
	}
}

/* (c) A scaled glyph keeps its ink: the source's sum times the square of the scale. */
static void
test_ink(void)
{
	static const struct zbl_font *const fonts[3] = {
		&zbl_font_regular, &zbl_font_bold, &zbl_font_mono
	};
	static const uint32_t characters[3] = { 'M', 'g', '@' };
	static const int sizes[4] = { 13, 26, 39, 52 };
	static uint32_t pixels[128U * 128U];
	struct zbl_canvas canvas;
	char text[2];
	double expected;
	double drawn;
	double scale;
	double difference;
	unsigned long total;
	unsigned font_index;
	unsigned character_index;
	unsigned size_index;
	unsigned point;
	int size;

	for (font_index = 0U; font_index < 3U; font_index++) {
		for (character_index = 0U; character_index < 3U; character_index++) {
			for (size_index = 0U; size_index < 4U; size_index++) {
				size = sizes[size_index];
				if (size > (int)fonts[font_index]->em)
					size = (int)fonts[font_index]->em;

				/* Draws white on black, so each point's red is its coverage. */
				memset(pixels, 0, sizeof(pixels));
				zbl_canvas_init(&canvas, pixels, 128U, 128U, 128U);
				text[0] = (char)characters[character_index];
				text[1] = '\0';
				zbl_text_draw(&canvas, fonts[font_index], sizes[size_index], 40, 80, 0xffffffU, text, 1U);
				total = 0UL;
				for (point = 0U; point < 128U * 128U; point++)
					total += (pixels[point] >> 16) & 0xffU;

				scale = (double)size / (double)fonts[font_index]->em;
				expected = glyph_ink(fonts[font_index], characters[character_index]) * scale * scale;
				drawn = (double)total;
				difference = drawn - expected;
				if (difference < 0.0)
					difference = -difference;
				if (difference > expected * 0.02) {
					printf("FAIL: ink of '%c' of face %u at %d px: %.0f drawn, %.0f expected\n",
						text[0], font_index, size, drawn, expected);
					failures++;
				}
			}
		}
	}
}

/* The sum of the coverage (0 to 255) of one character's source. */
static double
glyph_ink(
	const struct zbl_font *font,
	uint32_t character)
{
	const struct zbl_font_glyph *glyph;
	const uint8_t *row;
	double total;
	unsigned line;
	unsigned column;
	unsigned level;

	glyph = zbl_font_find(font, character);
	total = 0.0;
	for (line = 0U; line < glyph->height; line++) {
		row = font->bits + glyph->offset + line * ((glyph->width + 1U) / 2U);
		for (column = 0U; column < glyph->width; column++) {
			level = row[column / 2U];
			if ((column & 1U) == 0U)
				level >>= 4;
			level &= 0xfU;
			total += (double)(level * 17U);
		}
	}

	return total;
}

/* (d) The width measured is the width drawn, and grows with the size. */
static void
test_widths(void)
{
	static const char *const texts[5] = {
		"", "a", "Choose what to start", "Kernel \xe2\x80\x93 \xe2\x80\x9cvmunix\xe2\x80\x9d",
		"broken \xe2\x80 bytes \x80\x80"
	};
	static const struct zbl_font *const fonts[3] = {
		&zbl_font_regular, &zbl_font_bold, &zbl_font_mono
	};
	static const int sizes[7] = { 1, 8, 16, 26, 52, 64, 200 };
	static uint32_t pixels[1600U * 100U];
	struct zbl_canvas canvas;
	const char *sentence;
	double ratio;
	unsigned text_index;
	unsigned font_index;
	unsigned size_index;
	int width;
	int next;

	zbl_canvas_init(&canvas, pixels, 1600U, 100U, 1600U);
	for (font_index = 0U; font_index < 3U; font_index++) {
		for (text_index = 0U; text_index < 5U; text_index++) {
			for (size_index = 0U; size_index < 7U; size_index++) {
				width = zbl_text_width(fonts[font_index], sizes[size_index], texts[text_index], strlen(texts[text_index]));
				next = zbl_text_draw(&canvas, fonts[font_index], sizes[size_index], 30, 70, INK, texts[text_index], strlen(texts[text_index]));
				check(next == 30 + width, "the drawn width differs from the measured one");
				next = zbl_text_draw(&canvas, fonts[font_index], sizes[size_index], -400, 70, INK, texts[text_index], strlen(texts[text_index]));
				check(next == -400 + width, "the drawn width differs from the measured one left of the canvas");
			}
		}
	}

	/* A size past the em is the em, and one below 8 px is 8 px. */
	sentence = "Start zedBSD, choose what to start, recovery, command line";
	check(zbl_text_width(&zbl_font_regular, 200, sentence, strlen(sentence)) == zbl_text_width(&zbl_font_regular, 64, sentence, strlen(sentence)), "a size past the em is not held to it");
	check(zbl_text_width(&zbl_font_regular, 1, sentence, strlen(sentence)) == zbl_text_width(&zbl_font_regular, 8, sentence, strlen(sentence)), "a size below 8 px is not held to it");

	/* Twice the size is twice the width. */
	ratio = (double)zbl_text_width(&zbl_font_regular, 52, sentence, strlen(sentence)) / (double)zbl_text_width(&zbl_font_regular, 26, sentence, strlen(sentence));
	check(ratio > 1.98 && ratio < 2.02, "the width at 52 px is not twice the one at 26 px");

	/* An unknown character is drawn and measured as '?'. */
	check(zbl_text_width(&zbl_font_regular, 26, "\xe3\x81\x82", 3U) == zbl_text_width(&zbl_font_regular, 26, "?", 1U), "an unknown character is not '?'");
	check(zbl_text_width(&zbl_font_regular, 26, "\xff\xff", 2U) == zbl_text_width(&zbl_font_regular, 26, "??", 2U), "broken bytes are not one '?' each");
}

/* (e) Nothing outside the canvas or the clip changes. */
static void
test_edges(void)
{
	const uint32_t width = 200U;
	const uint32_t height = 120U;
	const uint32_t stride = 200U + GUARD_RIGHT;
	struct zbl_canvas canvas;
	uint32_t *buffer;
	size_t count;
	size_t index;

	count = (size_t)stride * (height + 2U * GUARD_ROWS);
	buffer = malloc(count * sizeof(*buffer));
	if (buffer == NULL) {
		check(0, "out of memory");
		return;
	}

	/* The whole canvas as the clip: only the guard area must stay. */
	for (index = 0U; index < count; index++)
		buffer[index] = SENTINEL;
	zbl_canvas_init(&canvas, buffer + (size_t)stride * GUARD_ROWS, width, height, stride);
	draw_everything(&canvas);
	check(changed_outside(buffer, width, height, 0, 0, (int)width, (int)height) == 0U, "drawing past the canvas changed the guard");
	check(changed_outside(buffer, width, height, 0, 0, 0, 0) != 0U, "nothing was drawn");

	/* A clip inside the canvas. */
	for (index = 0U; index < count; index++)
		buffer[index] = SENTINEL;
	zbl_canvas_clip(&canvas, 30, 20, 150, 90);
	draw_everything(&canvas);
	check(changed_outside(buffer, width, height, 30, 20, 150, 90) == 0U, "drawing past the clip changed a point");
	check(changed_outside(buffer, width, height, 0, 0, 0, 0) != 0U, "nothing was drawn inside the clip");

	/* A clip past the canvas is cut to it. */
	for (index = 0U; index < count; index++)
		buffer[index] = SENTINEL;
	zbl_canvas_clip(&canvas, -100, -100, 1000, 1000);
	draw_everything(&canvas);
	check(changed_outside(buffer, width, height, 0, 0, (int)width, (int)height) == 0U, "a clip past the canvas reached the guard");

	/* A clip that holds nothing. */
	for (index = 0U; index < count; index++)
		buffer[index] = SENTINEL;
	zbl_canvas_clip(&canvas, 90, 90, 40, 40);
	draw_everything(&canvas);
	check(changed_outside(buffer, width, height, 0, 0, 0, 0) == 0U, "an empty clip drew");

	free(buffer);
}

/* Draws every shape and text in and around a canvas of 200x120, some far outside it. */
static void
draw_everything(
	struct zbl_canvas *canvas)
{
	static const int places[9] = { -INT_MAX, -5000, -41, -1, 0, 57, 190, 5000, INT_MAX };
	static const int extents[7] = { -INT_MAX, -3, 0, 1, 40, 5000, INT_MAX };
	static const char text[] = "Mg@_\xe2\x80\x93";
	enum zbl_canvas_way way;
	unsigned place_x;
	unsigned place_y;
	unsigned extent;

	for (place_x = 0U; place_x < 9U; place_x++) {
		for (place_y = 0U; place_y < 9U; place_y++) {
			for (extent = 0U; extent < 7U; extent++) {
				zbl_canvas_fill(canvas, places[place_x], places[place_y], extents[extent], extents[extent], ACCENT);
				zbl_canvas_round(canvas, places[place_x], places[place_y], extents[extent], 30, 9, INK);
				zbl_canvas_round(canvas, places[place_x], places[place_y], 30, extents[extent], extents[extent], INK);
				zbl_canvas_frame(canvas, places[place_x], places[place_y], extents[extent], extents[extent], 12, 2, SOFT);
				zbl_canvas_frame(canvas, places[place_x], places[place_y], 30, 30, extents[extent], extents[extent], SOFT);
				zbl_canvas_check(canvas, places[place_x], places[place_y], extents[extent], INK);
				for (way = ZBL_CANVAS_LEFT; way <= ZBL_CANVAS_DOWN; way++)
					zbl_canvas_arrow(canvas, places[place_x], places[place_y], extents[extent], way, INK);
			}
			zbl_text_draw(canvas, &zbl_font_regular, 26, places[place_x], places[place_y], INK, text, strlen(text));
			zbl_text_draw(canvas, &zbl_font_mono, 48, places[place_x], places[place_y], INK, text, strlen(text));
		}
	}

	/* Ordinary shapes across the middle and the edges. */
	zbl_canvas_fill(canvas, -10, -10, 60, 60, ACCENT);
	zbl_canvas_round(canvas, 160, 80, 60, 60, 20, INK);
	zbl_canvas_frame(canvas, 10, 10, 180, 100, 14, 3, SOFT);
	zbl_canvas_check(canvas, 180, -8, 32, INK);
	zbl_text_draw(canvas, &zbl_font_bold, 40, -8, 8, INK, "Edge", 4U);
	zbl_text_draw(canvas, &zbl_font_regular, 64, 150, 130, INK, "Edge", 4U);
}

/* The number of points outside [left, right) x [top, bottom) of the canvas, guard included, that changed. */
static unsigned
changed_outside(
	const uint32_t *buffer,
	uint32_t width,
	uint32_t height,
	int left,
	int top,
	int right,
	int bottom)
{
	const uint32_t stride = width + GUARD_RIGHT;
	unsigned changed;
	int row;
	int column;

	changed = 0U;
	for (row = -(int)GUARD_ROWS; row < (int)(height + GUARD_ROWS); row++) {
		for (column = 0; column < (int)stride; column++) {
			if (row >= top && row < bottom && column >= left && column < right)
				continue;
			if (buffer[(size_t)((row + (int)GUARD_ROWS)) * stride + (size_t)column] != SENTINEL)
				changed++;
		}
	}

	return changed;
}

/* The shapes: a fill is exact, corners are round and blended, a frame is hollow, and marks stay in their boxes. */
static void
test_shapes(void)
{
	static uint32_t pixels[64U * 64U];
	struct zbl_canvas canvas;
	enum zbl_canvas_way way;
	unsigned row;
	unsigned column;
	unsigned inside;
	unsigned outside;
	unsigned blended;

	zbl_canvas_init(&canvas, pixels, 64U, 64U, 64U);

	/* A fill writes the colour and nothing else. */
	memset(pixels, 0, sizeof(pixels));
	zbl_canvas_fill(&canvas, 8, 8, 16, 16, ACCENT);
	check(pixels[8U * 64U + 8U] == ACCENT && pixels[23U * 64U + 23U] == ACCENT, "a fill misses its corners");
	check(pixels[7U * 64U + 8U] == 0U && pixels[24U * 64U + 23U] == 0U && pixels[8U * 64U + 24U] == 0U, "a fill reaches past its box");

	/* A circle: nothing in the corner, full in the middle and the middle of each side, blended points on the edge. */
	memset(pixels, 0, sizeof(pixels));
	zbl_canvas_round(&canvas, 8, 8, 40, 40, 20, 0xffffffU);
	check(pixels[8U * 64U + 8U] == 0U, "a circle fills its corner");
	check(pixels[28U * 64U + 28U] == 0xffffffU && pixels[28U * 64U + 8U] == 0xffffffU && pixels[8U * 64U + 28U] == 0xffffffU, "a circle misses its middle or sides");
	blended = 0U;
	for (row = 0U; row < 64U; row++) {
		for (column = 0U; column < 64U; column++) {
			if (pixels[row * 64U + column] != 0U && pixels[row * 64U + column] != 0xffffffU)
				blended++;
		}
	}
	check(blended > 0U, "a circle has no smooth edge");

	/* The four quarters of a circle are alike. */
	for (row = 0U; row < 40U; row++) {
		for (column = 0U; column < 40U; column++) {
			check(pixels[(8U + row) * 64U + 8U + column] == pixels[(8U + row) * 64U + 47U - column], "a circle is not the same left and right");
			check(pixels[(8U + row) * 64U + 8U + column] == pixels[(47U - row) * 64U + 8U + column], "a circle is not the same top and bottom");
		}
	}

	/* A frame is hollow, and its line is as thick as asked. */
	memset(pixels, 0, sizeof(pixels));
	zbl_canvas_frame(&canvas, 8, 8, 40, 40, 8, 3, 0xffffffU);
	check(pixels[28U * 64U + 28U] == 0U, "a frame fills its middle");
	check(pixels[28U * 64U + 8U] == 0xffffffU && pixels[28U * 64U + 10U] == 0xffffffU && pixels[28U * 64U + 11U] == 0U, "the frame's left line is not 3 points");
	check(pixels[8U * 64U + 28U] == 0xffffffU && pixels[47U * 64U + 28U] == 0xffffffU && pixels[48U * 64U + 28U] == 0U, "the frame's lines are not at its edges");

	/* A line as thick as the box fills it. */
	memset(pixels, 0, sizeof(pixels));
	zbl_canvas_frame(&canvas, 8, 8, 10, 10, 0, 20, 0xffffffU);
	check(pixels[13U * 64U + 13U] == 0xffffffU, "a thick frame is not filled");

	/* The check mark and the arrows draw something in their boxes and nothing outside. */
	for (way = ZBL_CANVAS_LEFT; way <= ZBL_CANVAS_DOWN + 1; way++) {
		memset(pixels, 0, sizeof(pixels));
		if (way <= ZBL_CANVAS_DOWN)
			zbl_canvas_arrow(&canvas, 16, 16, 32, way, 0xffffffU);
		else
			zbl_canvas_check(&canvas, 16, 16, 32, 0xffffffU);
		inside = 0U;
		outside = 0U;
		for (row = 0U; row < 64U; row++) {
			for (column = 0U; column < 64U; column++) {
				if (pixels[row * 64U + column] == 0U)
					continue;
				if (row >= 16U && row < 48U && column >= 16U && column < 48U)
					inside++;
				else
					outside++;
			}
		}
		check(inside > 32U && inside < 32U * 32U, "a mark draws nothing or everything");
		check(outside == 0U, "a mark draws outside its box");
	}
}

/* (f) Draws the sample screen at five sizes and writes each as a PPM file. */
static void
test_pictures(
	const char *directory)
{
	static const unsigned sizes[5][2] = {
		{ 640U, 480U }, { 1920U, 1080U }, { 1920U, 1200U }, { 2880U, 1800U }, { 3840U, 2160U }
	};
	struct zbl_canvas canvas;
	struct timespec begin;
	struct timespec end;
	uint32_t *pixels;
	double milliseconds;
	unsigned index;

	for (index = 0U; index < 5U; index++) {
		pixels = calloc((size_t)sizes[index][0] * sizes[index][1], sizeof(*pixels));
		if (pixels == NULL) {
			check(0, "out of memory");
			return;
		}
		zbl_canvas_init(&canvas, pixels, sizes[index][0], sizes[index][1], sizes[index][0]);

		clock_gettime(CLOCK_MONOTONIC, &begin);
		draw_screen(&canvas);
		clock_gettime(CLOCK_MONOTONIC, &end);
		milliseconds = (double)(end.tv_sec - begin.tv_sec) * 1000.0 + (double)(end.tv_nsec - begin.tv_nsec) / 1000000.0;
		printf("drew %ux%u in %.1f ms (under the sanitizers)\n", sizes[index][0], sizes[index][1], milliseconds);

		write_picture(directory, &canvas);
		free(pixels);
	}
}

/*
 * The mock's main screen.  Every size is a share of the width (u is a
 * hundredth of it), with the row's text never below 16 px.
 */
static void
draw_screen(
	struct zbl_canvas *canvas)
{
	static const char *const names[7] = {
		"Start zedBSD", "Choose what to start", "Recovery", "Command line",
		"Firmware settings", "Restart", "Turn off"
	};
	static const char *const details[7] = {
		"NVMe disk", "kernel, system, options", "repair without the installed system", "",
		"", "kmsg.debug=i915", ""
	};
	static const char *const keys[5] = { "", "Enter", "Space", "A-Z", "Esc" };
	static const char *const actions[5] = { "move", "choose", "turn on or off", "narrow", "back" };
	double u;
	double width;
	int panel_left;
	int panel_width;
	int panel_top;
	int panel_bottom;
	int x;
	int y;
	int inner;
	int row;
	int row_height;
	int row_size;
	int detail_size;
	int key_size;
	int box;
	int box_left;
	int box_top;
	int name_left;
	int detail_width;
	int detail_left;
	int arrow;
	int line_height;
	int key_top;
	int key_x;
	int index;

	zbl_canvas_fill(canvas, 0, 0, (int)canvas->width, (int)canvas->height, BACKGROUND);

	width = (double)canvas->width;
	u = width / 100.0;
	if (u < 16.0 / 1.35)
		u = 16.0 / 1.35;
	panel_width = (int)(52.0 * u);
	if (panel_width > (int)canvas->width)
		panel_width = (int)canvas->width;
	panel_left = ((int)canvas->width - panel_width) / 2;
	panel_top = (int)(4.0 * u);
	if (u > width / 100.0)
		panel_top = (int)u;
	panel_bottom = (int)canvas->height - panel_top;
	x = panel_left + (int)(2.2 * u);
	inner = panel_width - (int)(4.4 * u);
	y = panel_top + (int)(2.0 * u);

	/* The title and the line under it. */
	draw_text(canvas, &zbl_font_regular, (int)(2.0 * u + 0.5), x, y, (int)(2.6 * u), INK, "zedBSD");
	y += (int)(2.6 * u) + (int)(0.3 * u);
	draw_text(canvas, &zbl_font_regular, (int)(1.1 * u + 0.5), x, y, (int)(1.65 * u), SOFT,
		"Choose what to do \xe2\x80\x93 nothing changes the disk unless you \xe2\x80\x9csave\xe2\x80\x9d it.");
	y += (int)(1.65 * u) + (int)(1.0 * u);

	/* The seven rows, the first selected, with a check, a radio button and a turning value. */
	row_size = (int)(1.35 * u + 0.5);
	detail_size = (int)(1.05 * u + 0.5);
	row_height = (int)(1.35 * u * 1.4) + 2 * (int)(0.42 * u);
	for (row = 0; row < 7; row++) {
		if (row == 4)
			y += (int)(0.9 * u);
		if (row == 0)
			zbl_canvas_round(canvas, x, y, inner, row_height, (int)(0.6 * u), ACCENT);
		name_left = x + (int)(0.9 * u);

		/* The check box of the third row and the radio button of the fourth. */
		if (row == 2 || row == 3) {
			box = (int)(1.3 * u + 0.5);
			box_left = name_left;
			box_top = y + (row_height - box) / 2;
			if (row == 2) {
				zbl_canvas_frame(canvas, box_left, box_top, box, box, (int)(0.3 * u), (int)(0.13 * u + 0.5), INK);
				zbl_canvas_check(canvas, box_left, box_top, box, INK);
			} else {
				zbl_canvas_frame(canvas, box_left, box_top, box, box, box / 2, (int)(0.13 * u + 0.5), INK);
				zbl_canvas_round(canvas, box_left + (box - (int)(0.6 * u)) / 2, box_top + (box - (int)(0.6 * u)) / 2, (int)(0.6 * u), (int)(0.6 * u), box, INK);
			}
			name_left += box + (int)(0.9 * u);
		}
		draw_text(canvas, &zbl_font_regular, row_size, name_left, y, row_height, row == 0 ? 0xffffffU : INK, names[row]);

		/* The detail at the right, with the two arrows around the turning value. */
		detail_width = text_width(&zbl_font_regular, detail_size, details[row]);
		detail_left = x + inner - (int)(0.9 * u) - detail_width;
		arrow = (int)(u + 0.5);
		if (row == 5) {
			detail_left -= arrow + (int)(0.5 * u);
			zbl_canvas_arrow(canvas, detail_left - arrow - (int)(0.5 * u), y + (row_height - arrow) / 2, arrow, ZBL_CANVAS_LEFT, SOFT);
			zbl_canvas_arrow(canvas, detail_left + detail_width + (int)(0.5 * u), y + (row_height - arrow) / 2, arrow, ZBL_CANVAS_RIGHT, SOFT);
		}
		draw_text(canvas, &zbl_font_regular, detail_size, detail_left, y, row_height, row == 0 ? SELECTED_DETAIL : SOFT, details[row]);
		y += row_height;
	}

	/* The settings line in the mono face. */
	y += (int)(0.7 * u);
	line_height = (int)(1.5 * 0.98 * u) + 2 * (int)(0.6 * u);
	zbl_canvas_round(canvas, x, y, inner, line_height, (int)(0.5 * u), LINE_GROUND);
	draw_text(canvas, &zbl_font_mono, (int)(0.98 * u + 0.5), x + (int)(0.9 * u), y, line_height, INK,
		"kernel=rootpart:/boot/vmunix login=graphical 0O1lI|{}");

	/* The key guide at the bottom: a rule, then the key names in bold with what they do. */
	key_size = (int)(u + 0.5);
	key_top = panel_bottom - (int)(1.3 * u) - (int)(1.4 * u);
	zbl_canvas_fill(canvas, x, key_top - (int)(0.8 * u), inner, (int)(0.08 * u + 0.5), BOX_EDGE);
	key_x = x;
	for (index = 0; index < 5; index++) {
		if (index == 0) {
			arrow = key_size;
			zbl_canvas_arrow(canvas, key_x, key_top + ((int)(1.4 * u) - arrow) / 2, arrow, ZBL_CANVAS_UP, INK);
			zbl_canvas_arrow(canvas, key_x + arrow, key_top + ((int)(1.4 * u) - arrow) / 2, arrow, ZBL_CANVAS_DOWN, INK);
			key_x += 2 * arrow;
		} else {
			draw_text(canvas, &zbl_font_bold, key_size, key_x, key_top, (int)(1.4 * u), INK, keys[index]);
			key_x += text_width(&zbl_font_bold, key_size, keys[index]);
		}
		key_x += (int)(0.3 * u);
		draw_text(canvas, &zbl_font_regular, key_size, key_x, key_top, (int)(1.4 * u), SOFT, actions[index]);
		key_x += text_width(&zbl_font_regular, key_size, actions[index]) + (int)(1.6 * u);
	}
}

/* Draws one line of text centred in a line box that starts at top. */
static void
draw_text(
	struct zbl_canvas *canvas,
	const struct zbl_font *font,
	int pixels,
	int left,
	int top,
	int line_height,
	uint32_t color,
	const char *text)
{
	int size;
	int ascent;
	int descent;

	size = pixels;
	if (size > (int)font->em)
		size = (int)font->em;
	ascent = (font->ascent * size + font->em / 2) / font->em;
	descent = (-font->descent * size + font->em / 2) / font->em;
	zbl_text_draw(canvas, font, pixels, left, top + (line_height - ascent - descent) / 2 + ascent, color, text, strlen(text));
}

/* The width of a whole string. */
static int
text_width(
	const struct zbl_font *font,
	int pixels,
	const char *text)
{
	return zbl_text_width(font, pixels, text, strlen(text));
}

/* Writes a canvas as a PPM file named after its size. */
static void
write_picture(
	const char *directory,
	const struct zbl_canvas *canvas)
{
	char path[1024];
	FILE *output;
	uint32_t pixel;
	uint32_t row;
	uint32_t column;

	snprintf(path, sizeof(path), "%s/%ux%u.ppm", directory, (unsigned)canvas->width, (unsigned)canvas->height);
	output = fopen(path, "wb");
	if (output == NULL) {
		check(0, "a picture cannot be written");
		return;
	}
	fprintf(output, "P6\n%u %u\n255\n", (unsigned)canvas->width, (unsigned)canvas->height);
	for (row = 0U; row < canvas->height; row++) {
		for (column = 0U; column < canvas->width; column++) {
			pixel = canvas->pixels[(size_t)row * canvas->stride + column];
			fputc((int)((pixel >> 16) & 0xffU), output);
			fputc((int)((pixel >> 8) & 0xffU), output);
			fputc((int)(pixel & 0xffU), output);
		}
	}
	fclose(output);
}
