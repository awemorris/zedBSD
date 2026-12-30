/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Breaking a text into the lines a card draws it on (text-wrap.c).
 */

#ifndef KWL_TEXT_WRAP_H
#define KWL_TEXT_WRAP_H

#include "glass.h"

#include <stddef.h>
#include <stdint.h>

/* The longest text broken, with its end: what is past it is not looked at. */
#define KWL_TEXT_WRAP_BYTES	512U

/*
 * Finds the lines a text takes in limit pixels at a size: each line ends at
 * its last space that fits, else at the last character that fits and leaves
 * the next line one that may start it (a text without spaces, such as
 * Japanese, line-start.h); at most most lines, the last of which
 * takes the rest and is cut where it is drawn.  Writes each line's place in
 * the text and its length in bytes, and returns how many lines there are.
 */
unsigned kwl_text_wrap(struct kwl_server *server, enum glass_size size, const char *text, int32_t limit, unsigned most, size_t *start, size_t *length);

#endif
