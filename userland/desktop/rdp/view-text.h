/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text the Remote Desktop program's views set over several lines.
 */

#ifndef RDP_VIEW_TEXT_H
#define RDP_VIEW_TEXT_H

#include <keiland/keiland.h>

/* The space added under each line. */
#define VIEW_TEXT_LINE_EXTRA	4

/*
 * Sets a text within width from (x, y), over as many lines as it needs, and
 * returns the top of what follows; it only measures when drawing is 0.
 */
int rdp_view_text_wrapped(const struct kl_style *style, int x, int y, int width, const char *string, unsigned pixels, int bold, kl_color color, int drawing);

#endif
