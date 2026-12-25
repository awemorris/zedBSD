/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * UTF-8 mbtowc and mbrtowc implementations for the regular expressions on
 * Windows.
 */

#include "apps/terminal/win32/vi-tre-win32.h"
#include "src/libc/locale-collate.h"

#include <stdint.h>

/*
 * Decodes one UTF-8 character from s (up to n bytes) into *pwc.
 *
 * Code points above the Basic Multilingual Plane are mapped to U+FFFD so
 * that they fit in Windows' 16-bit wchar_t while preserving the exact UTF-8
 * byte count returned to the caller.
 */
int
vi_tre_mbtowc(
	wchar_t *pwc,
	const char *s,
	size_t n)
{
	const unsigned char *bytes;
	uint32_t code;
	size_t needed;
	size_t index;

	/* Null pointer queries whether the encoding is stateful (UTF-8 is not). */
	if (s == NULL)
		return 0;
	if (n == 0U)
		return -1;

	/* NUL byte terminates and returns 0 per ISO C mbtowc. */
	bytes = (const unsigned char *)s;
	if (bytes[0] == 0U) {
		if (pwc != NULL)
			*pwc = 0;
		return 0;
	}

	/* Single-byte ASCII. */
	if (bytes[0] < 0x80U) {
		if (pwc != NULL)
			*pwc = (wchar_t)bytes[0];
		return 1;
	}

	/* Determines the expected sequence length from the leading byte. */
	if (bytes[0] >= 0xc2U && bytes[0] <= 0xdfU) {
		needed = 2U;
		code = bytes[0] & 0x1fU;
	} else if (bytes[0] >= 0xe0U && bytes[0] <= 0xefU) {
		needed = 3U;
		code = bytes[0] & 0x0fU;
	} else if (bytes[0] >= 0xf0U && bytes[0] <= 0xf4U) {
		needed = 4U;
		code = bytes[0] & 0x07U;
	} else {
		return -1;
	}

	/* Ensures all continuation bytes are available. */
	if (n < needed)
		return -1;

	/* Reads and validates each continuation byte. */
	for (index = 1U; index < needed; index++) {
		if ((bytes[index] & 0xc0U) != 0x80U)
			return -1;
		code = (code << 6U) | (bytes[index] & 0x3fU);
	}

	/* Rejects overlong forms, UTF-16 surrogates, and out-of-range values. */
	if ((needed == 3U && code < 0x800U) ||
	    (needed == 4U && code < 0x10000U) ||
	    (code >= 0xd800U && code <= 0xdfffU) ||
	    code > 0x10ffffU)
		return -1;

	/* Stores the BMP code point or U+FFFD for supplementary planes. */
	if (pwc != NULL) {
		if (code > 0xffffU)
			*pwc = (wchar_t)0xfffdU;
		else
			*pwc = (wchar_t)code;
	}

	/* Returns the UTF-8 byte length consumed. */
	return (int)needed;
}

/*
 * Decodes one UTF-8 character for callers that hold a conversion state.
 *
 * The state is not used: this conversion only takes characters that are
 * complete in the bytes given, so nothing is carried between calls.  A cut
 * character is reported as (size_t)-1, the same as an invalid one.
 */
size_t
vi_tre_mbrtowc(
	wchar_t *pwc,
	const char *s,
	size_t n,
	mbstate_t *state)
{
	int used;

	(void)state;

	/* Converts the character with the stateless conversion. */
	used = vi_tre_mbtowc(pwc, s, n);
	if (used < 0)
		return (size_t)-1;

	/* Succeeded: reports the bytes the character took. */
	return (size_t)used;
}

/*
 * The collating symbol [.name.] and the equivalence class [=name=] as the C
 * locale has them (the patterns' locale has no collation tables here): a
 * name of one character stands for that character, and a character's class
 * is the character alone.
 */
int
__zed_collate_symbol(
	locale_t locale,
	const char *name,
	size_t length,
	uint32_t *seq,
	size_t *seq_len)
{
	wchar_t wc;
	int used;

	(void)locale;
	if (length == 0U)
		return -1;
	used = vi_tre_mbtowc(&wc, name, length);
	if (used <= 0 || (size_t)used != length)
		return -1;
	seq[0] = (uint32_t)wc;
	*seq_len = 1U;
	return 0;
}

int
__zed_collate_equiv(
	locale_t locale,
	uint32_t character,
	uint32_t *out,
	size_t capacity)
{
	(void)locale;
	if (capacity == 0U)
		return 0;
	out[0] = character;
	return 1;
}
