/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Finding characters in the loader menu's font tables, and reading the
 * UTF-8 of the text they draw.  Nothing here calls the firmware or a C
 * library.
 */

#include "menu-font.h"

/* The character a broken sequence reads as. */
#define ZBL_FONT_BROKEN		'?'

static size_t font_continued(const unsigned char *bytes, size_t length, size_t need, uint32_t *value);

/*
 * Finds the glyph of a character in a face.
 *
 * Returns NULL when the face does not hold the character.
 */
const struct zbl_font_glyph *
zbl_font_find(
	const struct zbl_font *font,
	uint32_t character)
{
	unsigned low;
	unsigned high;
	unsigned middle;
	uint32_t held;

	/* Halves the table, which is in the order of the characters, until one is left. */
	low = 0U;
	high = font->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		held = font->glyphs[middle].character;
		if (held == character) {
			/* Succeeded: the character is in the face. */
			return &font->glyphs[middle];
		}
		if (held < character)
			low = middle + 1U;
		else
			high = middle;
	}

	/* The face does not hold the character. */
	return NULL;
}

/*
 * Reads one character of a UTF-8 text.
 *
 * Returns the number of bytes taken, at least one while any is left and zero
 * when length is zero.  A broken sequence -- a byte no sequence holds, a
 * sequence cut off, a long form, a surrogate or a value past the last
 * character -- reads as one '?' and takes one byte.
 */
size_t
zbl_font_decode(
	const char *text,
	size_t length,
	uint32_t *character)
{
	const unsigned char *bytes;
	uint32_t value;
	uint32_t smallest;
	size_t need;
	size_t taken;
	unsigned char lead;

	/* Nothing is left to read. */
	*character = ZBL_FONT_BROKEN;
	if (length == 0U)
		return 0U;

	/* One byte of ASCII is itself. */
	bytes = (const unsigned char *)text;
	lead = bytes[0];
	if (lead < 0x80U) {
		*character = lead;
		return 1U;
	}

	/* The lead byte names how long the sequence is and the least value that length may hold. */
	if ((lead & 0xe0U) == 0xc0U) {
		need = 2U;
		value = (uint32_t)(lead & 0x1fU);
		smallest = 0x80U;
	} else if ((lead & 0xf0U) == 0xe0U) {
		need = 3U;
		value = (uint32_t)(lead & 0x0fU);
		smallest = 0x800U;
	} else if ((lead & 0xf8U) == 0xf0U) {
		need = 4U;
		value = (uint32_t)(lead & 0x07U);
		smallest = 0x10000U;
	} else {
		/* A continuation byte with no lead, or a byte no sequence holds. */
		return 1U;
	}

	/* Takes the continuation bytes. */
	taken = font_continued(bytes, length, need, &value);
	if (taken != need)
		return 1U;

	/* Refuses a long form, a surrogate and a value past the last character. */
	if (value < smallest || value > 0x10ffffU)
		return 1U;
	if (value >= 0xd800U && value <= 0xdfffU)
		return 1U;
	*character = value;

	/* Succeeded: the whole sequence is taken. */
	return need;
}

/* Gathers the continuation bytes into value; returns how many bytes of the sequence are well formed. */
static size_t
font_continued(
	const unsigned char *bytes,
	size_t length,
	size_t need,
	uint32_t *value)
{
	size_t index;

	/* Each continuation byte carries six more bits. */
	for (index = 1U; index < need; index++) {
		if (index >= length)
			return index;
		if ((bytes[index] & 0xc0U) != 0x80U)
			return index;
		*value = (*value << 6) | (uint32_t)(bytes[index] & 0x3fU);
	}

	return need;
}
