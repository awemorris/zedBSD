/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The emoji of a text: the code points drawn as an emoji's picture by
 * default, and where a sequence of code points that one picture stands for
 * (a skin tone, a joined group, a flag, a keycap, a variation selector)
 * starts and ends.  Both are properties of the characters alone: no font is
 * looked at, so what edits a text uses them too.
 */

#ifndef KEILAND_BROWSER_TEXT_EMOJI_H
#define KEILAND_BROWSER_TEXT_EMOJI_H

#include <stddef.h>
#include <stdint.h>

/* What text_emoji_sequence finds. */
#define TEXT_EMOJI_NONE		0	/* no sequence: the character stands by itself */
#define TEXT_EMOJI_PICTURE	1	/* drawn as a picture */
#define TEXT_EMOJI_FLAG		2	/* a pair of regional indicators, or a flag with tags */
#define TEXT_EMOJI_PLAIN	3	/* asked for in its text form (U+FE0E) */

/* Finds the emoji sequence that starts at a place in a text (emoji.c). */
int text_emoji_sequence(const uint16_t *text, size_t length, size_t offset, size_t *units);

/* Tells whether a code point is drawn as an emoji's picture by default (emoji.c). */
int text_emoji_presentation(uint32_t code_point);

/* Tells whether a code point takes the emoji's picture with no variation selector (emoji.c). */
int text_emoji_default(uint32_t code_point);

#endif
