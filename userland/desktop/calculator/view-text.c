/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calculator's numbers as drawn.  A power of ten and a few signs are
 * written with superscript characters (the minus and the digits), which the
 * fonts draw unevenly or not at all.  Each run of them is drawn instead as the
 * plain minus and digits, smaller and raised, so that it looks the same
 * whatever font holds them.  Measuring and drawing go through the same runs.
 */

#include "view-text.h"

#include <keiland/keiland_text.h>

#include <string.h>

/* The size of a raised run, in tenths of the text's, and how far up, as a divisor of the text's size. */
#define TEXT_RAISED_TENTHS	6U
#define TEXT_RAISE_DIVISOR	3U

/* The most bytes of one raised run drawn at once (a longer one is drawn in pieces). */
#define TEXT_RUN_ROOM		64U

/* The minus sign a raised minus is drawn with. */
#define TEXT_MINUS		"\xe2\x88\x92"

/*
 * The superscript characters, and what each is drawn as.
 */
static const struct {
	const char *raised;
	const char *plain;
} text_raised[] = {
	{"\xe2\x81\xbb", TEXT_MINUS},
	{"\xe2\x81\xb0", "0"},
	{"\xc2\xb9", "1"},
	{"\xc2\xb2", "2"},
	{"\xc2\xb3", "3"},
	{"\xe2\x81\xb4", "4"},
	{"\xe2\x81\xb5", "5"},
	{"\xe2\x81\xb6", "6"},
	{"\xe2\x81\xb7", "7"},
	{"\xe2\x81\xb8", "8"},
	{"\xe2\x81\xb9", "9"}
};

static int text_walk(const struct kl_style *style, int x, int baseline, const char *text, size_t length, unsigned pixels, int bold, const kl_color *color);
static size_t text_raised_at(const char *text, size_t length, const char **plain);
static size_t text_plain_run(const char *text, size_t length);

/*
 * Measures a text with its superscript runs as they are drawn.
 */
int
calc_view_text_width(
	const struct kl_style *style,
	const char *text,
	size_t length,
	unsigned pixels,
	int bold)
{
	int width;

	/* Measured by the walk that draws, without a colour. */
	width = text_walk(style, 0, 0, text, length, pixels, bold, NULL);

	/* Succeeded: reports the width. */
	return width;
}

/*
 * Draws a text with its superscript runs raised and small.
 */
int
calc_view_text_draw(
	const struct kl_style *style,
	int x,
	int baseline,
	const char *text,
	size_t length,
	unsigned pixels,
	int bold,
	kl_color color)
{
	int width;

	/* The walk that measures, with a colour to draw in. */
	width = text_walk(style, x, baseline, text, length, pixels, bold, &color);

	/* Succeeded: reports the width. */
	return width;
}

/* Goes through the runs of a text, drawing each when there is a colour.  Returns the width. */
static int
text_walk(
	const struct kl_style *style,
	int x,
	int baseline,
	const char *text,
	size_t length,
	unsigned pixels,
	int bold,
	const kl_color *color)
{
	char run[TEXT_RUN_ROOM];
	const char *plain;
	const char *part;
	unsigned part_pixels;
	size_t part_length;
	size_t used;
	size_t taken;
	size_t at;
	int part_baseline;
	int width;
	int part_width;

	/* One run at a time, ordinary or raised. */
	width = 0;
	at = 0U;
	while (at < length) {
		/* An ordinary run is drawn as it is. */
		part = text + at;
		part_length = text_plain_run(part, length - at);
		part_pixels = pixels;
		part_baseline = baseline;
		at += part_length;

		/* A raised run is gathered as its plain characters. */
		if (part_length == 0U) {
			used = 0U;
			while (at < length && used + sizeof(TEXT_MINUS) <= sizeof(run)) {
				taken = text_raised_at(text + at, length - at, &plain);
				if (taken == 0U)
					break;

				/* Its plain form is gathered. */
				memcpy(run + used, plain, strlen(plain));
				used += strlen(plain);
				at += taken;
			}

			/* The gathered run is drawn smaller and higher. */
			part = run;
			part_length = used;
			part_pixels = (pixels * TEXT_RAISED_TENTHS + 5U) / 10U;
			part_baseline = baseline - (int)(pixels / TEXT_RAISE_DIVISOR);
		}

		/* A scaled canvas draws a run a little narrower or wider than measured; the next follows what was drawn. */
		if (color != NULL) {
			part_width = kl_text_draw(style->text, style->canvas, x + width, part_baseline, part, part_length,
			    part_pixels, bold, *color);
		} else {
			part_width = kl_text_width(style->text, part, part_length, part_pixels, bold);
		}

		/* The next run starts after this one. */
		width += part_width;
	}

	/* Succeeded: the width of every run. */
	return width;
}

/* Finds the superscript character at the start of a text: its length, and what it is drawn as; 0 for none. */
static size_t
text_raised_at(
	const char *text,
	size_t length,
	const char **plain)
{
	size_t size;
	size_t i;
	int order;

	/* Each superscript character is looked for at the start. */
	for (i = 0U; i < sizeof(text_raised) / sizeof(text_raised[0]); i++) {
		size = strlen(text_raised[i].raised);
		if (size > length)
			continue;

		/* A match gives its length and its plain form. */
		order = memcmp(text, text_raised[i].raised, size);
		if (order == 0) {
			*plain = text_raised[i].plain;
			return size;
		}
	}

	/* Succeeded: an ordinary character. */
	return 0U;
}

/* Counts the bytes before the first superscript character. */
static size_t
text_plain_run(
	const char *text,
	size_t length)
{
	const char *plain;
	size_t raised;
	size_t at;

	/* A UTF-8 character's later bytes are never taken for a superscript's first. */
	for (at = 0U; at < length; at++) {
		raised = text_raised_at(text + at, length - at, &plain);
		if (raised != 0U)
			break;
	}

	/* Succeeded: the length of the ordinary run. */
	return at;
}
