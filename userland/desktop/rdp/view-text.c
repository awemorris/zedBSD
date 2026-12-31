/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text the Remote Desktop program's views set over several lines, broken
 * where libkeiland says a line may break.
 */

#include "view-text.h"

#include <string.h>

/*
 * Sets a text within width from (x, y), over as many lines as it needs, and
 * returns the top of what follows; it only measures when drawing is 0.
 */
int
rdp_view_text_wrapped(
	const struct kl_style *style,
	int x,
	int y,
	int width,
	const char *string,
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
	while (*string != '\0') {
		/* The part that fits; all of it when not even a word does. */
		length = strlen(string);
		take = kl_text_break(style->text, string, pixels, bold, width);
		if (take == 0U || take > length)
			take = length;

		/* Draws the line, unless only its room is wanted. */
		if (drawing)
			(void)kl_text_draw(style->text, style->canvas, x, y + line.ascent, string, take, pixels, bold, color);

		/* The next line goes under this one. */
		y += line.height + VIEW_TEXT_LINE_EXTRA;

		/* The next line starts at its first character. */
		string += take;
		while (*string == ' ')
			string++;
	}

	/* Succeeded: where the next part starts. */
	return y;
}
