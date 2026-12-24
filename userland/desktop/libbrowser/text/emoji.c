/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The emoji of a text: the Emoji_Presentation and Emoji_Modifier_Base
 * properties, and the sequences of code points that one picture stands for
 * (UTS #51), cut as Chromium's emoji scanner cuts them.
 *
 * The tables are taken from the Unicode Character Database 17.0.0
 * (emoji-data.txt).  Copyright (C) 1991-2026 Unicode, Inc.  Distributed
 * under the Unicode License V3 (https://www.unicode.org/license.txt): the
 * copyright and permission notice appears with all copies of the data
 * files, in userland/base/licenses/browser/Unicode-License-V3, which is
 * installed as /usr/share/licenses/browser/Unicode-License-V3.
 */

#include "text/emoji.h"
#include "text/grapheme.h"
#include "base/base.h"

#include <stddef.h>

/* The first code point of the Emoji_Presentation table: every one below it is no emoji by default. */
#define EMOJI_FIRST	0x231aU

/* The code points a sequence is made of. */
#define EMOJI_ZWJ		0x200dU	/* the zero width joiner */
#define EMOJI_KEYCAP		0x20e3U	/* the combining enclosing keycap */
#define EMOJI_TEXT_SELECTOR	0xfe0eU	/* the text presentation selector */
#define EMOJI_SELECTOR		0xfe0fU	/* the emoji presentation selector */
#define EMOJI_BLACK_FLAG	0x1f3f4U	/* the base of a flag with tags */
#define EMOJI_TAG_FIRST		0xe0020U	/* the first tag character of a flag's name */
#define EMOJI_TAG_LAST		0xe007eU	/* the last one */
#define EMOJI_TAG_CANCEL	0xe007fU	/* what ends a flag's name */

/* A range of code points, first to last inclusive. */
struct emoji_range {
	uint32_t first;
	uint32_t last;
};

/*
 * The ranges of Emoji_Presentation, in order and not overlapping; constant
 * for the life of the program.
 */
static const struct emoji_range emoji_ranges[] = {
	{ 0x0231A, 0x0231B },
	{ 0x023E9, 0x023EC },
	{ 0x023F0, 0x023F0 },
	{ 0x023F3, 0x023F3 },
	{ 0x025FD, 0x025FE },
	{ 0x02614, 0x02615 },
	{ 0x02648, 0x02653 },
	{ 0x0267F, 0x0267F },
	{ 0x02693, 0x02693 },
	{ 0x026A1, 0x026A1 },
	{ 0x026AA, 0x026AB },
	{ 0x026BD, 0x026BE },
	{ 0x026C4, 0x026C5 },
	{ 0x026CE, 0x026CE },
	{ 0x026D4, 0x026D4 },
	{ 0x026EA, 0x026EA },
	{ 0x026F2, 0x026F3 },
	{ 0x026F5, 0x026F5 },
	{ 0x026FA, 0x026FA },
	{ 0x026FD, 0x026FD },
	{ 0x02705, 0x02705 },
	{ 0x0270A, 0x0270B },
	{ 0x02728, 0x02728 },
	{ 0x0274C, 0x0274C },
	{ 0x0274E, 0x0274E },
	{ 0x02753, 0x02755 },
	{ 0x02757, 0x02757 },
	{ 0x02795, 0x02797 },
	{ 0x027B0, 0x027B0 },
	{ 0x027BF, 0x027BF },
	{ 0x02B1B, 0x02B1C },
	{ 0x02B50, 0x02B50 },
	{ 0x02B55, 0x02B55 },
	{ 0x1F004, 0x1F004 },
	{ 0x1F0CF, 0x1F0CF },
	{ 0x1F18E, 0x1F18E },
	{ 0x1F191, 0x1F19A },
	{ 0x1F1E6, 0x1F1FF },
	{ 0x1F201, 0x1F201 },
	{ 0x1F21A, 0x1F21A },
	{ 0x1F22F, 0x1F22F },
	{ 0x1F232, 0x1F236 },
	{ 0x1F238, 0x1F23A },
	{ 0x1F250, 0x1F251 },
	{ 0x1F300, 0x1F320 },
	{ 0x1F32D, 0x1F335 },
	{ 0x1F337, 0x1F37C },
	{ 0x1F37E, 0x1F393 },
	{ 0x1F3A0, 0x1F3CA },
	{ 0x1F3CF, 0x1F3D3 },
	{ 0x1F3E0, 0x1F3F0 },
	{ 0x1F3F4, 0x1F3F4 },
	{ 0x1F3F8, 0x1F43E },
	{ 0x1F440, 0x1F440 },
	{ 0x1F442, 0x1F4FC },
	{ 0x1F4FF, 0x1F53D },
	{ 0x1F54B, 0x1F54E },
	{ 0x1F550, 0x1F567 },
	{ 0x1F57A, 0x1F57A },
	{ 0x1F595, 0x1F596 },
	{ 0x1F5A4, 0x1F5A4 },
	{ 0x1F5FB, 0x1F64F },
	{ 0x1F680, 0x1F6C5 },
	{ 0x1F6CC, 0x1F6CC },
	{ 0x1F6D0, 0x1F6D2 },
	{ 0x1F6D5, 0x1F6D8 },
	{ 0x1F6DC, 0x1F6DF },
	{ 0x1F6EB, 0x1F6EC },
	{ 0x1F6F4, 0x1F6FC },
	{ 0x1F7E0, 0x1F7EB },
	{ 0x1F7F0, 0x1F7F0 },
	{ 0x1F90C, 0x1F93A },
	{ 0x1F93C, 0x1F945 },
	{ 0x1F947, 0x1F9FF },
	{ 0x1FA70, 0x1FA7C },
	{ 0x1FA80, 0x1FA8A },
	{ 0x1FA8E, 0x1FAC6 },
	{ 0x1FAC8, 0x1FAC8 },
	{ 0x1FACD, 0x1FADC },
	{ 0x1FADF, 0x1FAEA },
	{ 0x1FAEF, 0x1FAF8 },
};

/*
 * The ranges of Emoji_Modifier_Base, in order and not overlapping; constant
 * for the life of the program.
 */
static const struct emoji_range emoji_modifier_bases[] = {
	{ 0x0261D, 0x0261D },
	{ 0x026F9, 0x026F9 },
	{ 0x0270A, 0x0270D },
	{ 0x1F385, 0x1F385 },
	{ 0x1F3C2, 0x1F3C4 },
	{ 0x1F3C7, 0x1F3C7 },
	{ 0x1F3CA, 0x1F3CC },
	{ 0x1F442, 0x1F443 },
	{ 0x1F446, 0x1F450 },
	{ 0x1F466, 0x1F478 },
	{ 0x1F47C, 0x1F47C },
	{ 0x1F481, 0x1F483 },
	{ 0x1F485, 0x1F487 },
	{ 0x1F48F, 0x1F48F },
	{ 0x1F491, 0x1F491 },
	{ 0x1F4AA, 0x1F4AA },
	{ 0x1F574, 0x1F575 },
	{ 0x1F57A, 0x1F57A },
	{ 0x1F590, 0x1F590 },
	{ 0x1F595, 0x1F596 },
	{ 0x1F645, 0x1F647 },
	{ 0x1F64B, 0x1F64F },
	{ 0x1F6A3, 0x1F6A3 },
	{ 0x1F6B4, 0x1F6B6 },
	{ 0x1F6C0, 0x1F6C0 },
	{ 0x1F6CC, 0x1F6CC },
	{ 0x1F90C, 0x1F90C },
	{ 0x1F90F, 0x1F90F },
	{ 0x1F918, 0x1F91F },
	{ 0x1F926, 0x1F926 },
	{ 0x1F930, 0x1F939 },
	{ 0x1F93C, 0x1F93E },
	{ 0x1F977, 0x1F977 },
	{ 0x1F9B5, 0x1F9B6 },
	{ 0x1F9B8, 0x1F9B9 },
	{ 0x1F9BB, 0x1F9BB },
	{ 0x1F9CD, 0x1F9CF },
	{ 0x1F9D1, 0x1F9DD },
	{ 0x1FAC3, 0x1FAC5 },
	{ 0x1FAF0, 0x1FAF8 },
};

static int emoji_range_contains(const struct emoji_range *ranges, size_t count, uint32_t code_point);
static size_t emoji_decode(const uint16_t *text, size_t length, size_t offset, uint32_t *code_point);
static size_t emoji_joined_sequence(const uint16_t *text, size_t length, size_t offset, int *kind);
static size_t emoji_tag_sequence(const uint16_t *text, size_t length, size_t offset);

/*
 * Tells whether a code point has the Emoji_Presentation property: it is
 * drawn as an emoji's picture unless something asks for its text form.
 */
int
text_emoji_presentation(
	uint32_t code_point)
{
	int found;

	/* Most text lies below the first emoji. */
	if (code_point < EMOJI_FIRST)
		return 0;

	/* Looks the code point up in the table. */
	found = emoji_range_contains(emoji_ranges, sizeof(emoji_ranges) / sizeof(emoji_ranges[0]), code_point);
	if (!found)
		return 0;

	/* Succeeded: the code point is drawn as a picture by default. */
	return 1;
}

/*
 * Tells whether a code point takes the emoji's picture when no variation
 * selector asks for one: Emoji_Presentation, or a base of the skin tone
 * modifiers (a few of which have a text form by default, and are drawn as
 * pictures all the same).
 */
int
text_emoji_default(
	uint32_t code_point)
{
	int presentation;
	int base;

	/* The characters drawn as pictures by default. */
	presentation = text_emoji_presentation(code_point);
	if (presentation)
		return 1;

	/* The bases of the skin tones. */
	base = emoji_range_contains(emoji_modifier_bases, sizeof(emoji_modifier_bases) / sizeof(emoji_modifier_bases[0]), code_point);
	if (!base)
		return 0;

	/* Succeeded: the code point is a base of the skin tones. */
	return 1;
}

/*
 * Finds the emoji sequence that starts at offset in a text (UTF-16 units,
 * length of them, offset inside them): a keycap, a pair of regional
 * indicators, a flag with tags, a character asked for in its text form, or
 * characters with variation selectors, skin tones and zero width joiners.
 * *units is always set: the units the sequence covers, or, for
 * TEXT_EMOJI_NONE, those of the character at offset.  A joiner at the end of
 * a sequence is not part of it.
 */
int
text_emoji_sequence(
	const uint16_t *text,
	size_t length,
	size_t offset,
	size_t *units)
{
	uint32_t first;
	uint32_t next;
	uint32_t third;
	size_t used;
	size_t next_used;
	size_t third_used;
	size_t at;
	int kind;
	int keycap;
	int pictographic;
	int tagged;

	/* The first character, which stands alone unless a sequence is found. */
	used = emoji_decode(text, length, offset, &first);
	*units = used;
	if (offset + used >= length)
		return TEXT_EMOJI_NONE;
	next_used = emoji_decode(text, length, offset + used, &next);

	/* A digit, a number sign or an asterisk can be a keycap. */
	keycap = 0;
	if (first >= '0' && first <= '9')
		keycap = 1;
	else if (first == '#' || first == '*')
		keycap = 1;

	/* A keycap's first character is a picture or text only when a variation selector says so. */
	if (keycap) {
		if (next == EMOJI_SELECTOR)
			kind = TEXT_EMOJI_PICTURE;
		else if (next == EMOJI_TEXT_SELECTOR)
			kind = TEXT_EMOJI_PLAIN;
		else
			return TEXT_EMOJI_NONE;

		/* The enclosing keycap mark, when it follows, belongs to the sequence. */
		at = offset + used + next_used;
		if (at < length) {
			third_used = emoji_decode(text, length, at, &third);
			if (third == EMOJI_KEYCAP)
				at += third_used;
		}
		*units = at - offset;
		return kind;
	}

	/* Two regional indicators are a flag; one alone is not a sequence. */
	if (first >= 0x1f1e6U && first <= 0x1f1ffU) {
		if (next < 0x1f1e6U || next > 0x1f1ffU)
			return TEXT_EMOJI_NONE;
		*units = used + next_used;
		return TEXT_EMOJI_FLAG;
	}

	/* The other sequences start with a pictograph. */
	pictographic = text_grapheme_pictographic(first);
	if (!pictographic)
		return TEXT_EMOJI_NONE;

	/* A text selector asks for the text form. */
	if (next == EMOJI_TEXT_SELECTOR) {
		*units = used + next_used;
		return TEXT_EMOJI_PLAIN;
	}

	/* A black flag with tags names a region, and is one flag when the cancel tag ends it. */
	tagged = 0;
	if (first == EMOJI_BLACK_FLAG && next >= EMOJI_TAG_FIRST && next <= EMOJI_TAG_LAST)
		tagged = 1;
	if (tagged) {
		at = emoji_tag_sequence(text, length, offset + used);
		if (at == 0)
			return TEXT_EMOJI_NONE;
		*units = at - offset;
		return TEXT_EMOJI_FLAG;
	}

	/* Characters with selectors, skin tones and joiners. */
	at = emoji_joined_sequence(text, length, offset, &kind);
	if (kind == TEXT_EMOJI_NONE)
		return TEXT_EMOJI_NONE;
	*units = at - offset;

	/* Succeeded: the sequence is drawn as a picture. */
	return kind;
}

/* Tells whether a code point is in one of a table's ranges. */
static int
emoji_range_contains(
	const struct emoji_range *ranges,
	size_t count,
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* A binary search of the ranges. */
	low = 0;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (code_point < ranges[middle].first) {
			high = middle;
		} else if (code_point > ranges[middle].last) {
			low = middle + 1U;
		} else {
			return 1;
		}
	}

	/* Succeeded: the code point is in no range. */
	return 0;
}

/* Reads the code point at offset (inside the text) and gives the units it takes. */
static size_t
emoji_decode(
	const uint16_t *text,
	size_t length,
	size_t offset,
	uint32_t *code_point)
{
	size_t used;

	/* One unit, or the two of a surrogate pair. */
	used = wb_utf16_decode(text + offset, length - offset, code_point);

	/* Succeeded: the units read. */
	return used;
}

/*
 * Walks the characters of a sequence that starts with a pictograph: each is
 * followed by the emoji selector or (a base only) by a skin tone, and a
 * joiner with a pictograph after it goes on to the next.  Gives where it
 * ends, and *kind: TEXT_EMOJI_NONE for a single character with none of
 * them.
 */
static size_t
emoji_joined_sequence(
	const uint16_t *text,
	size_t length,
	size_t offset,
	int *kind)
{
	uint32_t code_point;
	uint32_t next;
	uint32_t after;
	size_t used;
	size_t next_used;
	size_t at;
	int base;
	int pictographic;

	/* One character of the sequence at a time, none of them a sequence yet. */
	*kind = TEXT_EMOJI_NONE;
	at = offset;
	for (;;) {
		used = emoji_decode(text, length, at, &code_point);
		at += used;
		if (at >= length)
			break;

		/* Its selector, or (for a base) its skin tone. */
		next_used = emoji_decode(text, length, at, &next);
		if (next == EMOJI_SELECTOR) {
			at += next_used;
			*kind = TEXT_EMOJI_PICTURE;
		} else if (next >= 0x1f3fbU && next <= 0x1f3ffU) {
			base = emoji_range_contains(emoji_modifier_bases, sizeof(emoji_modifier_bases) / sizeof(emoji_modifier_bases[0]), code_point);
			if (base) {
				at += next_used;
				*kind = TEXT_EMOJI_PICTURE;
			}
		}

		/* A joiner and the pictograph after it go on; a joiner with nothing to join is left out. */
		if (at >= length)
			break;
		next_used = emoji_decode(text, length, at, &next);
		if (next != EMOJI_ZWJ || at + next_used >= length)
			break;

		/* The character after the joiner. */
		emoji_decode(text, length, at + next_used, &after);
		pictographic = text_grapheme_pictographic(after);
		if (!pictographic)
			break;
		at += next_used;
		*kind = TEXT_EMOJI_PICTURE;
	}

	/* Succeeded: where the sequence ends. */
	return at;
}

/*
 * Walks the tags from offset and gives where the cancel tag that ends them
 * ends, or 0 when no cancel tag follows them.
 */
static size_t
emoji_tag_sequence(
	const uint16_t *text,
	size_t length,
	size_t offset)
{
	uint32_t code_point;
	size_t used;
	size_t at;

	/* The tags, up to the one that cancels them. */
	at = offset;
	while (at < length) {
		used = emoji_decode(text, length, at, &code_point);
		if (code_point == EMOJI_TAG_CANCEL)
			return at + used;
		if (code_point < EMOJI_TAG_FIRST || code_point > EMOJI_TAG_LAST)
			return 0;
		at += used;
	}

	/* No cancel tag ended them. */
	return 0;
}
