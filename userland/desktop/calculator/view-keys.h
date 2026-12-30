/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Drawing the calculator's keys.
 */

#ifndef CALCULATOR_VIEW_KEYS_H
#define CALCULATOR_VIEW_KEYS_H

#include "view.h"

/* Draws the keys of the view's layout on their card. */
void calc_view_draw_keys(const struct calc_view *view, const struct kl_style *style);

#endif
