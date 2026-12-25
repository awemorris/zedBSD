/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The subject of a match, the part of it decoded into characters, and the
 * conditions of the anchors.
 */

#ifndef SRC_LIBC_REGEX_RX_TEXT_H
#define SRC_LIBC_REGEX_RX_TEXT_H

#include "src/libc/regex/rx-base.h"

/* The bytes a match looks at. */
struct zed_rx_subject {
	/* The string given to regexec; offsets are from here. */
	const char *bytes;

	/* bytes[start] .. bytes[end - 1] are matched. */
	size_t start;
	size_t end;

	/* The character before start for the word assertions, or ZED_RX_CODE_NONE. */
	zed_rx_code before_start;

	/* REG_NOTBOL, REG_NOTEOL, REG_NEWLINE given: 1 or 0. */
	int not_bol;
	int not_eol;
	int newline;
};

/* A part of the subject as characters; the positions 0 .. count lie between them. */
struct zed_rx_window {
	/* How many characters. */
	size_t count;

	/* The characters, count of them; owned. */
	zed_rx_code *code;

	/* The byte offset of each position, count + 1 of them (offset[0] the window's start); owned. */
	size_t *offset;

	/* The character before position 0 and the one at position count, or ZED_RX_CODE_NONE. */
	zed_rx_code before;
	zed_rx_code after;

	/* 1 if position 0 is the subject's start, and if position count is its end. */
	int at_start;
	int at_end;
};

/*
 * Decodes subject bytes from .. to - 1 (subject start <= from <= to <= end,
 * both at character starts) with __zed_rx_decode; before is the character
 * before from (ZED_RX_CODE_NONE when from is the start).  Returns REG_OK or
 * REG_ESPACE (window is then empty).
 */
int __zed_rx_window_load(struct zed_rx_window *window, const struct zed_rx_subject *subject, size_t from, size_t to, zed_rx_code before);

/* Frees a window; it may be empty. */
void __zed_rx_window_free(struct zed_rx_window *window);

/*
 * Reads the character that ends just before position (position > floor, floor a
 * character start), without reading anything before floor: a character of two
 * bytes or more that ends exactly at position, or else the last byte alone.
 * Stores its code and returns its length in bytes.
 */
size_t __zed_rx_decode_before(const char *bytes, size_t floor, size_t position, zed_rx_code *code);

/*
 * Returns 1 if the assertion holds between previous and next (either may be
 * ZED_RX_CODE_NONE), where at_start and at_end tell whether the position is
 * the subject's start and end.  The caller passes
 * subject->before_start as previous at the subject's start.
 */
int __zed_rx_assert_holds(int assertion, zed_rx_code previous, zed_rx_code next, int at_start, int at_end, const struct zed_rx_subject *subject);

#endif
