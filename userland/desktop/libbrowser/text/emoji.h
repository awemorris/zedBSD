/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The code points whose default presentation is the emoji's picture
 * (Emoji_Presentation), which the text system draws from the colour emoji
 * font before its own fallback faces.
 */

#ifndef KEILAND_BROWSER_TEXT_EMOJI_H
#define KEILAND_BROWSER_TEXT_EMOJI_H

#include <stdint.h>

/* Tells whether a code point is drawn as an emoji's picture by default (emoji.c). */
int text_emoji_presentation(uint32_t code_point);

#endif
