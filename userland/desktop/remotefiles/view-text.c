/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text of view-text.h, broken where libkeiland says a line may break, and
 * the words of a size, to a tenth of a unit of a thousand as Files writes it.
 */

#include "userland/desktop/remotefiles/view-text.h"

#include <stdio.h>
#include <string.h>

/* The bytes of one unit to the next. */
#define TEXT_KILO	1000U

/*
 * Sets a text within width from (x, y), over as many lines as it needs, and
 * returns the top of what follows; it only measures when drawing is 0.
 */
int
rf_text_wrapped(
	const struct kl_style *style,
	int x,
	int y,
	int width,
	const char *text,
	unsigned pixels,
	int bold,
	kl_color color,
	int drawing)
{
	struct kl_text_line line;
	size_t length;
	size_t take;

	/* The height of a line at this size. */
	kl_text_metrics(style->text, pixels, &line);

	/* Sets one line at a time until the text is used up. */
	while (*text != '\0') {
		/* The part that fits; all of it when not even a word does. */
		length = strlen(text);
		take = kl_text_break(style->text, text, pixels, bold, width);
		if (take == 0U || take > length)
			take = length;

		/* Draws the line, unless only its room is wanted. */
		if (drawing)
			(void)kl_text_draw(style->text, style->canvas, x, y + line.ascent, text, take, pixels, bold, color);
		y += line.height + RF_TEXT_LINE_EXTRA;

		/* The next line starts at its first character. */
		text += take;
		while (*text == ' ')
			text++;
	}

	/* Succeeded: where the next part starts. */
	return y;
}

/*
 * Writes a size in bytes in the largest unit it reaches, to a tenth; below a
 * kilobyte it is a part of one.  The units are not translated.
 */
void
rf_text_size(
	uint64_t size,
	char *text,
	size_t room)
{
	static const char *const units[] = { "KB", "MB", "GB", "TB" };
	uint64_t scale;
	uint64_t tenths;
	unsigned unit;

	/* The largest unit the size reaches. */
	unit = 0U;
	scale = TEXT_KILO;
	while (unit < 3U && size >= scale * TEXT_KILO) {
		scale *= TEXT_KILO;
		unit++;
	}

	/* The size in that unit, rounded to a tenth. */
	tenths = (size / scale) * 10U + ((size % scale) * 10U + scale / 2U) / scale;
	(void)snprintf(text, room, "%llu.%llu %s", (unsigned long long)(tenths / 10U), (unsigned long long)(tenths % 10U), units[unit]);
}
