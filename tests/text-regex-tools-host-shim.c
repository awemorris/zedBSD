/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What tests/text-regex-tools-host-test.sh takes from the host, compiled with
 * the host's headers: the decoding of characters as the zedBSD C library has
 * it, and the two collation entry points that regcomp calls.
 */

#include "src/libc/locale-collate.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

size_t zed_mbrtowc(wchar_t *result, const char *bytes, size_t count, mbstate_t *state);
int zed_mbtowc(wchar_t *result, const char *bytes, size_t count);

/* What zed_mbtowc and a zed_mbrtowc without a state keep between calls. */
static mbstate_t internal_state;

/*
 * Decodes one character.  A locale of one byte to a character takes every
 * byte as it is, as zedBSD's C locale does (the host's refuses the high
 * ones); another locale is the host's UTF-8.
 */
size_t
zed_mbrtowc(
	wchar_t *result,
	const char *bytes,
	size_t count,
	mbstate_t *state)
{
	unsigned char byte;
	size_t used;

	/* A call without a state uses the one kept here. */
	if (state == NULL)
		state = &internal_state;

	/* A null text returns to the initial state. */
	if (bytes == NULL) {
		memset(state, 0, sizeof(*state));
		return 0;
	}

	/* One byte to a character: the byte is its own value. */
	if (MB_CUR_MAX == 1) {
		if (count == 0)
			return (size_t)-2;

		byte = (unsigned char)bytes[0];
		if (result != NULL)
			*result = (wchar_t)byte;
		if (byte == 0)
			return 0;

		/* Succeeded: one byte. */
		return 1;
	}

	/* UTF-8; a refused byte leaves no partial character behind. */
	used = mbrtowc(result, bytes, count, state);
	if (used == (size_t)-1) {
		memset(state, 0, sizeof(*state));
		return used;
	}

	/* Succeeded: the length of the character, or -2 for a part of one. */
	return used;
}

/*
 * Decodes one character as the zedBSD mbtowc does.
 */
int
zed_mbtowc(
	wchar_t *result,
	const char *bytes,
	size_t count)
{
	static mbstate_t state;
	size_t used;

	/* A null text returns to the initial state. */
	if (bytes == NULL) {
		memset(&state, 0, sizeof(state));
		return 0;
	}

	/* Refuses a byte that begins no character, and a part of a character. */
	used = zed_mbrtowc(result, bytes, count, &state);
	if (used == (size_t)-1)
		return -1;
	if (used == (size_t)-2)
		return -1;

	/* Succeeded: the length of the character. */
	return (int)used;
}

/*
 * The collating symbol [.name.]: the programs' patterns here use none.
 */
int
__zed_collate_symbol(
	locale_t locale,
	const char *name,
	size_t length,
	uint32_t *seq,
	size_t *seq_len)
{
	(void)locale;
	(void)name;
	(void)length;
	(void)seq;
	(void)seq_len;

	/* No name is a collating element. */
	return -1;
}

/*
 * The equivalence class [=c=]: the character alone, as in the C locale.
 */
int
__zed_collate_equiv(
	locale_t locale,
	uint32_t character,
	uint32_t *out,
	size_t capacity)
{
	(void)locale;

	/* No room, no character. */
	if (capacity == 0U)
		return 0;

	/* Succeeded: the character itself. */
	out[0] = character;
	return 1;
}
