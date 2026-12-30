/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The places of the card and the keys.
 */

#include "layout.h"

#include <string.h>

/*
 * Not written yet.
 */
void
calc_layout_make(
	struct calc_layout *layout,
	int width,
	int height,
	int gap)
{
	/* Not written yet. */
	memset(layout, 0, sizeof(*layout));
	(void)width;
	(void)height;
	(void)gap;
}

/*
 * Not written yet.
 */
int
calc_layout_key_at(
	const struct calc_layout *layout,
	double x,
	double y)
{
	/* Not written yet. */
	(void)layout;
	(void)x;
	(void)y;

	return 0;
}
