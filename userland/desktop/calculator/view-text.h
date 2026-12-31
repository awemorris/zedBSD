/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calculator's numbers as drawn: the raised digits of powers are drawn
 * small and high from the plain digits.
 */

#ifndef CALCULATOR_VIEW_TEXT_H
#define CALCULATOR_VIEW_TEXT_H

#include <keiland/keiland_widgets.h>

#include <stddef.h>

/* How wide a text is as calc_view_text_draw draws it. */
int calc_view_text_width(const struct kl_style *style, const char *text, size_t length, unsigned pixels, int bold);

/* Draws a text from x on the baseline, raising its superscript digits.  Returns its width. */
int calc_view_text_draw(const struct kl_style *style, int x, int baseline, const char *text, size_t length, unsigned pixels, int bold, kl_color color);

#endif
