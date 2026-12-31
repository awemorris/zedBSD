/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Breaking a text into the lines a card draws it on: the security key's
 * dialog, the permission dialog and the login screen's power failure all
 * wrap their texts this way, by the widths glass.c gives.
 */

#include "text-wrap.h"

#include "userland/desktop/line-start.h"

#include <string.h>

/*
 * Finds where a text wraps to fit limit pixels (text-wrap.h).
 */
unsigned
kwl_text_wrap(
	struct kwl_server *server,
	enum glass_size size,
	const char *text,
	int32_t limit,
	unsigned most,
	size_t *start,
	size_t *length)
{
	char piece[KWL_TEXT_WRAP_BYTES];
	size_t total;
	size_t at;
	size_t end;
	size_t next;
	size_t space;
	unsigned count;
	int32_t width;

	/* No line yet. */
	count = 0U;
	total = strnlen(text, sizeof(piece) - 1U);

	/* Each line from where the last one ended. */
	at = 0U;
	while (at < total && count < most) {
		/* A line starts after the spaces that ended the last. */
		while (at < total && text[at] == ' ')
			at++;

		/* Stops when the text is used up. */
		if (at >= total)
			break;

		/* The last line takes the rest. */
		if (count == most - 1U) {
			start[count] = at;
			length[count] = total - at;
			count++;
			break;
		}

		/* The line grows a character at a time while it fits, noting its last space. */
		end = at;
		space = 0U;
		while (end < total) {
			next = end + 1U;
			while (next < total && ((unsigned char)text[next] & 0xC0U) == 0x80U)
				next++;

			/* A space is where a line may break, the words before it fitting even when it does not. */
			if (text[end] == ' ')
				space = end;

			/* Measures the piece so far. */
			memcpy(piece, text + at, next - at);
			piece[next - at] = '\0';
			width = glass_text_width(server, size, piece);
			if (width > limit)
				break;

			/* Takes the character into the line. */
			end = next;
		}

		/* Cut inside the text: at its last space unless that leaves almost nothing of a Japanese line, else where a line may start. */
		if (end < total && space > at &&
		    ((space - at) * 2U >= end - at || (unsigned char)text[end] < DESKTOP_LINE_WIDE)) {
			end = space;
		} else if (end < total) {
			end = at + desktop_line_start_back(text + at, end - at);
		}

		/* A character wider than the line still takes a line of its own. */
		if (end == at) {
			end = at + 1U;
			while (end < total && ((unsigned char)text[end] & 0xC0U) == 0x80U)
				end++;
		}

		/* The line. */
		start[count] = at;
		length[count] = end - at;
		count++;
		at = end;
	}

	/* The lines found. */
	return count;
}
