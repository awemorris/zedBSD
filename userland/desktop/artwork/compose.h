/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How text an input method is composing shows: a ground and an ink for the
 * reading (or the segments not being converted) and for the segment being
 * converted, where that segment or the input method's cursor is in the
 * composed text, and whether the composed text stands on a ground at all.
 *
 * The one table and the one rule live here, in a header the compositor and
 * the applications' libraries include: every place that draws composed text
 * passes through them, so that all look the same and cut the ranges the same
 * way.  Nothing calls into another library for them.
 *
 * The ground and the ink of a state are always used together.  A light text
 * takes the dark set and a dark text the light one, whatever the appearance,
 * so that a black field in a light page and a white box on a dark desktop
 * come out right without the ground being looked at.  Colours are
 * 0xAARRGGBB, not premultiplied, opaque.
 */

#ifndef KEILAND_ARTWORK_COMPOSE_H
#define KEILAND_ARTWORK_COMPOSE_H

#include <stddef.h>
#include <stdint.h>

/* The light set: the reading's ground and ink, and the segment being converted's. */
#define KA_COMPOSE_LIGHT_GROUND		0xffb6d2f5U
#define KA_COMPOSE_LIGHT_INK		0xff1f2328U
#define KA_COMPOSE_LIGHT_FOCUS_GROUND	0xff2563ebU
#define KA_COMPOSE_LIGHT_FOCUS_INK	0xffffffffU

/* The dark set. */
#define KA_COMPOSE_DARK_GROUND		0xff3a5a98U
#define KA_COMPOSE_DARK_INK		0xffdcdfe6U
#define KA_COMPOSE_DARK_FOCUS_GROUND	0xff93c5fdU
#define KA_COMPOSE_DARK_FOCUS_INK	0xff101828U

/*
 * The end an input method gives with its cursor's place (begin) when the
 * composed text is to stand on no ground, in the field's own ink (SKK's
 * letters).  Public programs see it as KL_WINDOW_PREEDIT_BARE.
 */
#define KA_COMPOSE_BARE			(-2)

/* The grounds and inks of composed text: the reading or the other segments, and the segment being converted. */
struct ka_compose_colors {
	uint32_t ground;
	uint32_t ink;
	uint32_t focus_ground;
	uint32_t focus_ink;
};

/*
 * Where the input method's cursor is in the composed text a program holds:
 * the segment being converted (focused), or the cursor's place (caret), or
 * neither (begin and end are the text's end).  bare says the text stands on
 * no ground.
 */
struct ka_compose_range {
	size_t begin;
	size_t end;
	int focused;
	int caret;
	int bare;
};

/*
 * Gives the set that suits text that is light (the dark set) or not (the
 * light one).
 */
static inline const struct ka_compose_colors *
ka_compose_colors_of(
	int light_text)
{
	static const struct ka_compose_colors light = {
		KA_COMPOSE_LIGHT_GROUND,
		KA_COMPOSE_LIGHT_INK,
		KA_COMPOSE_LIGHT_FOCUS_GROUND,
		KA_COMPOSE_LIGHT_FOCUS_INK
	};
	static const struct ka_compose_colors dark = {
		KA_COMPOSE_DARK_GROUND,
		KA_COMPOSE_DARK_INK,
		KA_COMPOSE_DARK_FOCUS_GROUND,
		KA_COMPOSE_DARK_FOCUS_INK
	};

	/* A light text stands on the dark set's grounds. */
	if (light_text)
		return &dark;

	/* A dark text stands on the light set's. */
	return &light;
}

/* Tells whether a colour (0xRRGGBB, any alpha) is light. */
static inline int
ka_compose_light(
	uint32_t text)
{
	uint32_t weighted;

	/* The luminance's weights of red, green and blue, in ten thousandths. */
	weighted = 2126U * ((text >> 16) & 0xffU) + 7152U * ((text >> 8) & 0xffU) + 722U * (text & 0xffU);

	/* Above the middle of 0 to 255. */
	if (weighted / 10000U > 128U)
		return 1;

	/* A dark colour. */
	return 0;
}

/*
 * Fits the offsets an input method gave to the length bytes of text held
 * (the program may hold less than was sent).  A negative offset is no
 * segment and no cursor.  Else both are cut to the length and moved back to
 * a character's first byte; a segment is what is left between them, and the
 * cursor is at begin when the offsets came as one place (or reversed).  An
 * end of KA_COMPOSE_BARE is a cursor at begin in text on no ground.
 */
static inline void
ka_compose_range_of(
	const char *text,
	size_t length,
	int32_t begin,
	int32_t end,
	struct ka_compose_range *range)
{
	size_t from;
	size_t to;
	int bare;

	/* Text on no ground has its cursor at begin, as if both offsets came as that place. */
	bare = 0;
	if (begin >= 0 && end == KA_COMPOSE_BARE) {
		end = begin;
		bare = 1;
	}

	/* Nothing: the cursor is hidden. */
	if (begin < 0 || end < 0) {
		range->begin = length;
		range->end = length;
		range->focused = 0;
		range->caret = 0;
		range->bare = 0;
		return;
	}

	/* Within the text held. */
	from = (size_t)begin;
	to = (size_t)end;
	if (from > length)
		from = length;

	/* The other end too. */
	if (to > length)
		to = length;

	/* On a character's first byte. */
	while (from > 0U &&
	       from < length &&
	       ((unsigned char)text[from] & 0xc0U) == 0x80U)
		from--;

	/* The other end too. */
	while (to > 0U &&
	       to < length &&
	       ((unsigned char)text[to] & 0xc0U) == 0x80U)
		to--;

	/* A segment being converted. */
	if (from < to) {
		range->begin = from;
		range->end = to;
		range->focused = 1;
		range->caret = 0;
		range->bare = bare;
		return;
	}

	/* Else one place, which is a cursor only when it came as one. */
	range->begin = from;
	range->end = from;
	range->focused = 0;
	range->caret = 0;
	if (begin >= end)
		range->caret = 1;

	/* The ground, or none, as the input method said. */
	range->bare = bare;
}

/*
 * Drops a character cut short at the text's end (a copy that ran out of
 * room) and returns the length left.
 */
static inline size_t
ka_compose_trim(
	char *text)
{
	size_t length;
	size_t start;
	size_t bytes;
	unsigned char lead;

	/* The text's length, and its last character's first byte. */
	length = 0U;
	while (text[length] != '\0')
		length++;

	/* An empty text has no character to cut. */
	if (length == 0U)
		return 0U;

	/* Back over the continuation bytes to the first byte. */
	start = length - 1U;
	while (start > 0U && ((unsigned char)text[start] & 0xc0U) == 0x80U)
		start--;

	/* The bytes that first byte announces. */
	lead = (unsigned char)text[start];
	bytes = 1U;
	if (lead >= 0xf0U)
		bytes = 4U;
	else if (lead >= 0xe0U)
		bytes = 3U;
	else if (lead >= 0xc0U)
		bytes = 2U;

	/* A character short of them goes. */
	if (start + bytes > length) {
		text[start] = '\0';
		return start;
	}

	/* The text ends with a whole character. */
	return length;
}

#endif
