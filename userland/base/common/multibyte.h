/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Steps through text one character of the locale at a time.
 *
 * A byte that begins no character, or ends none, counts as one character of
 * its own, so that a program gets past text in another encoding.
 */

#ifndef USERLAND_COMMON_MULTIBYTE_H
#define USERLAND_COMMON_MULTIBYTE_H

#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <wchar.h>

/*
 * Buffered state for reading one multibyte character at a time from a stream.
 *
 * Bytes already read ahead while decoding an incomplete or invalid sequence
 * wait in pending until subsequent calls consume them; ended records that the
 * stream reached end-of-file so it is not read again.
 */
struct multibyte_reader {
	FILE *stream;
	unsigned char pending[MB_LEN_MAX];
	size_t count;
	int ended;
};

/*
 * One decoded character or one invalid byte returned by multibyte_read.
 *
 * bytes holds the exact input bytes of length length; valid is nonzero when
 * those bytes formed a character of the locale, in which case character holds
 * its wide value.
 */
struct multibyte_unit {
	char bytes[MB_LEN_MAX];
	size_t length;
	wchar_t character;
	int valid;
};

size_t multibyte_next(const char *text, size_t length, size_t position, wchar_t *character);
size_t multibyte_before(const char *text, size_t position, wchar_t *character);
size_t multibyte_advance(size_t column, wchar_t character, int valid);
int multibyte_read(struct multibyte_reader *reader, struct multibyte_unit *unit);

#endif
