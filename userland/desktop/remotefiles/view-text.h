/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text the window of Remote Files sets over several lines, and the words
 * of a size in bytes.
 */

#ifndef REMOTEFILES_VIEW_TEXT_H
#define REMOTEFILES_VIEW_TEXT_H

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>

/* The space added under each line. */
#define RF_TEXT_LINE_EXTRA	4

/* Sets text within width from (x, y) over as many lines as it needs; the top of what follows.  drawing 0 only measures. */
int rf_text_wrapped(const struct kl_style *style, int x, int y, int width, const char *text, unsigned pixels, int bold, kl_color color, int drawing);
void rf_text_size(uint64_t size, char *text, size_t room);	/* a size as Files writes it */

#endif
