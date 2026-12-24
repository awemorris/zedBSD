/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test (BUG-957): a kl_text whose kl_text_open failed (the font is
 * missing) stays usable.  Every entry point must return without a crash,
 * with width 0 and nothing drawn, and kl_text_close may run twice.  Before
 * the fix text_glyph reached text_slot with no cache and crashed (SEGV).
 *
 * libkeiland's text.c, canvas.c and libtruetype are compiled unchanged;
 * only kl_tr_language and kl_color_glyph are stubbed.
 */

#include <keiland/keiland.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "internal.h"

struct kl_color_image;

/* Stubs for the symbols text.c takes from the translation and picture layers. */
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

#define CANVAS_W 64
#define CANVAS_H 32

static uint32_t pixels[CANVAS_W * CANVAS_H];

/* True when the canvas still holds the pattern it was cleared to. */
static int
untouched(void)
{
	int index;

	for (index = 0; index < CANVAS_W * CANVAS_H; index++) {
		if (pixels[index] != 0x12345678U)
			return 0;
	}
	return 1;
}

/* A canvas over the pixels, cleared to the pattern. */
static void
clear(
	struct kl_canvas *canvas)
{
	int index;

	for (index = 0; index < CANVAS_W * CANVAS_H; index++)
		pixels[index] = 0x12345678U;
	CHECK(kl_canvas_init(canvas, pixels, CANVAS_W, CANVAS_W, CANVAS_H) == 0);
}

static void
use_all(
	struct kl_text *text)
{
	struct kl_canvas canvas;
	struct kl_text_line line;
	char out[64];
	size_t length;
	const char *ascii = "Abc def";
	const char *wide = "\xe3\x81\x82\xe6\x97\xa5 \xf0\x9f\x98\x80";

	/* Metrics fall back to an estimate from the size. */
	memset(&line, 0, sizeof(line));
	kl_text_metrics(text, 14, &line);
	CHECK(line.height > 0);

	/* Width is 0 for every string, in the ASCII, Japanese and emoji ranges and for both weights. */
	CHECK(kl_text_width(text, ascii, strlen(ascii), 14, 0) == 0);
	CHECK(kl_text_width(text, ascii, strlen(ascii), 14, 1) == 0);
	CHECK(kl_text_width(text, wide, strlen(wide), 14, 0) == 0);
	CHECK(kl_text_width(text, ascii, strlen(ascii), 0, 0) == 0);
	CHECK(kl_text_width(text, ascii, strlen(ascii), 255, 0) == 0);

	/* Drawing returns 0 and leaves the canvas as it was. */
	clear(&canvas);
	CHECK(kl_text_draw(text, &canvas, 2, 20, ascii, strlen(ascii), 14, 0, 0xffffffffU) == 0);
	CHECK(kl_text_draw(text, &canvas, 2, 20, wide, strlen(wide), 14, 1, 0xffffffffU) == 0);
	CHECK(untouched());
	kl_canvas_release(&canvas);

	/* The scaled path (text_draw_scaled). */
	clear(&canvas);
	kl_canvas_set_scale(&canvas, 192);
	CHECK(kl_text_draw(text, &canvas, 2, 10, ascii, strlen(ascii), 14, 0, 0xffffffffU) == 0);
	CHECK(untouched());
	kl_canvas_release(&canvas);

	/* Drawing to a width. */
	clear(&canvas);
	CHECK(kl_text_draw_fit(text, &canvas, 2, 20, ascii, 14, 0, 40, 0xffffffffU) == 0);
	CHECK(kl_text_draw_fit(text, &canvas, 2, 20, ascii, 14, 0, -1, 0xffffffffU) == 0);
	CHECK(untouched());
	kl_canvas_release(&canvas);

	/* Fitting: nothing measures wider than the width, so the string is copied whole; a negative width cannot hold it. */
	memset(out, 'x', sizeof(out));
	length = kl_text_fit(text, "abc", 14, 0, 100, out, sizeof(out));
	CHECK(length == 3 && strcmp(out, "abc") == 0);
	memset(out, 'x', sizeof(out));
	length = kl_text_fit(text, "abc", 14, 0, -1, out, sizeof(out));
	CHECK(length < sizeof(out) && out[length] == '\0');

	/* Breaking: nothing is wide, so the whole string is one line. */
	CHECK(kl_text_break(text, "abc def", 14, 0, 10) == strlen("abc def"));
}

int
main(void)
{
	struct kl_text text;
	unsigned face;
	int error;

	/* A font that does not exist: the open fails and nothing stays open. */
	error = kl_text_open(&text, "/nonexistent/keiland.ttf", "/nonexistent/fallback.ttf");
	CHECK(error == ENOENT);
	CHECK(text.cache == NULL);
	CHECK(text.cache_size == 0U);
	CHECK(text.faces[0].face == NULL);

	/* Every entry point survives it. */
	use_all(&text);

	/* No font was opened into the closed struct (the emoji font is tried only after the guard). */
	CHECK(text.emoji_tried == 0);
	CHECK(text.ja_tried == 0);
	CHECK(text.scripts_tried == 0U);
	for (face = 0; face < KL_TEXT_FACES; face++)
		CHECK(text.faces[face].face == NULL);
	CHECK(text.cache == NULL);

	/* Closing is harmless, twice and then used once more. */
	kl_text_close(&text);
	kl_text_close(&text);
	use_all(&text);
	kl_text_close(&text);

	/* A struct never opened, zeroed as a client's static is, behaves the same. */
	memset(&text, 0, sizeof(text));
	use_all(&text);
	kl_text_close(&text);

	if (failures != 0) {
		printf("FAIL (%d checks)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
