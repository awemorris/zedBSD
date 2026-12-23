/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The words of a security key's dialog that the compositor did not write
 * (key-text.h).  A page, a client or a key chooses them, so what could
 * make the dialog read differently from what it says is taken out: control
 * characters, the marks that reorder text or join and hide it, the byte
 * order mark, the annotation marks and the tag characters.  Only libc is
 * used.
 */

#include "key-text.h"

#include <stdint.h>
#include <string.h>

/* U+2026 HORIZONTAL ELLIPSIS, which ends a cut text, and its size in UTF-8. */
#define TEXT_CUT	"\xe2\x80\xa6"
#define TEXT_CUT_SIZE	3U

/* A run of characters, its first and its last. */
struct text_range {
	uint32_t first;
	uint32_t last;
};

/*
 * The characters left out of a text, in their order: the C0 and C1 controls
 * (and DEL), the soft hyphen, the combining grapheme joiner, the Arabic
 * letter mark, the Hangul fillers, the Khmer inherent vowels, the Mongolian
 * variation selectors, the zero width characters and directional marks, the
 * line and paragraph separators and directional embeddings and overrides,
 * the invisible operators and isolates, the blank Braille pattern, the
 * Hangul filler, the variation selectors, the byte order mark, the halfwidth
 * Hangul filler, the unassigned specials and the interlinear annotation
 * marks, the shorthand and musical format controls, and the plane of tags
 * and further variation selectors.  Read only.
 */
static const struct text_range text_hidden[] = {
	{ 0x0000U, 0x001fU },
	{ 0x007fU, 0x009fU },
	{ 0x00adU, 0x00adU },
	{ 0x034fU, 0x034fU },
	{ 0x061cU, 0x061cU },
	{ 0x115fU, 0x1160U },
	{ 0x17b4U, 0x17b5U },
	{ 0x180bU, 0x180fU },
	{ 0x200bU, 0x200fU },
	{ 0x2028U, 0x202eU },
	{ 0x2060U, 0x206fU },
	{ 0x2800U, 0x2800U },
	{ 0x3164U, 0x3164U },
	{ 0xfe00U, 0xfe0fU },
	{ 0xfeffU, 0xfeffU },
	{ 0xffa0U, 0xffa0U },
	{ 0xfff0U, 0xfffbU },
	{ 0x1bca0U, 0x1bca3U },
	{ 0x1d173U, 0x1d17aU },
	{ 0xe0000U, 0xe0fffU },
};

static size_t text_decode(const uint8_t *bytes, size_t length, uint32_t *character);
static int text_shown(uint32_t character);

/*
 * Copies a text fit to be drawn in the security key dialog, and gives its
 * length.
 */
size_t
kwl_key_text_clean(
	char *out,
	size_t size,
	const char *text,
	size_t length,
	size_t characters)
{
	const uint8_t *bytes;
	uint32_t character;
	size_t offset;
	size_t written;
	size_t taken;
	size_t step;
	int shown;
	int cut;

	/* A buffer of no room takes nothing, not even the NUL. */
	if (size == 0U)
		return 0U;

	/* Each whole character in turn, until the text ends or is no longer text. */
	bytes = (const uint8_t *)text;
	offset = 0U;
	written = 0U;
	taken = 0U;
	cut = 0;
	while (offset < length) {
		step = text_decode(bytes + offset, length - offset, &character);
		if (step == 0U)
			break;

		/* What turns or hides text is left out and not counted. */
		shown = text_shown(character);
		if (!shown) {
			offset += step;
			continue;
		}

		/* One more would pass the number of characters or the buffer: the text is cut here. */
		if (taken == characters || step > size - 1U - written) {
			cut = 1;
			break;
		}

		/* The character goes over as it is. */
		memcpy(out + written, bytes + offset, step);
		written += step;
		offset += step;
		taken++;
	}

	/* A cut text says so, where the mark still fits. */
	if (cut && size - 1U - written >= TEXT_CUT_SIZE) {
		memcpy(out + written, TEXT_CUT, TEXT_CUT_SIZE);
		written += TEXT_CUT_SIZE;
	}

	/* Succeeded: the text ends within the buffer. */
	out[written] = '\0';
	return written;
}

/*
 * Reads the UTF-8 character at bytes, of which length remain.  Returns the
 * bytes it takes, or 0 at a NUL or at anything that is not UTF-8 (a longer
 * form than the character needs, a surrogate, a value past U+10FFFF, a
 * sequence cut short).
 */
static size_t
text_decode(
	const uint8_t *bytes,
	size_t length,
	uint32_t *character)
{
	uint32_t value;
	uint32_t smallest;
	size_t need;
	size_t index;

	/* The first byte tells how many there are and the smallest value they may hold. */
	if (bytes[0] == 0x00U) {
		return 0U;
	} else if (bytes[0] < 0x80U) {
		*character = bytes[0];
		return 1U;
	} else if (bytes[0] >= 0xc2U && bytes[0] <= 0xdfU) {
		need = 2U;
		value = bytes[0] & 0x1fU;
		smallest = 0x80U;
	} else if (bytes[0] >= 0xe0U && bytes[0] <= 0xefU) {
		need = 3U;
		value = bytes[0] & 0x0fU;
		smallest = 0x800U;
	} else if (bytes[0] >= 0xf0U && bytes[0] <= 0xf4U) {
		need = 4U;
		value = bytes[0] & 0x07U;
		smallest = 0x10000U;
	} else {
		return 0U;
	}

	/* The whole sequence is there. */
	if (length < need)
		return 0U;

	/* Each continuation byte adds six bits. */
	for (index = 1U; index < need; index++) {
		/* A byte that does not continue ends the sequence short. */
		if ((bytes[index] & 0xc0U) != 0x80U)
			return 0U;
		value = (value << 6U) | (bytes[index] & 0x3fU);
	}

	/* A form longer than needed, a surrogate and a value past the last are not UTF-8. */
	if (value < smallest)
		return 0U;
	if (value >= 0xd800U && value <= 0xdfffU)
		return 0U;
	if (value > 0x10ffffU)
		return 0U;

	/* Succeeded: the character and its bytes. */
	*character = value;
	return need;
}

/* Tells whether a character is drawn: 1, or 0 for one that turns or hides text. */
static int
text_shown(
	uint32_t character)
{
	size_t index;

	/* Looks for a run that holds it. */
	for (index = 0U; index < sizeof(text_hidden) / sizeof(text_hidden[0]); index++) {
		/* A character inside a run is left out. */
		if (character >= text_hidden[index].first && character <= text_hidden[index].last)
			return 0;
	}

	/* Succeeded: it is drawn. */
	return 1;
}
