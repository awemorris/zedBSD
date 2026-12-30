/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The hint of the start, and the size everything of the menu is measured in.
 */

#include "bootloader/common/boot-menu-draw.h"

/* Gives the pixels of hundredths of the base width. */
int
zbl_menu_pixels(
	uint32_t width,
	uint32_t height,
	unsigned hundredths)
{
	(void)width;
	(void)height;
	(void)hundredths;
	return 0;
}

/* Finds the rectangle of a screen the start hint takes. */
void
zbl_menu_hint_box(
	uint32_t width,
	uint32_t height,
	struct zbl_menu_box *box)
{
	(void)width;
	(void)height;
	box->left = 0;
	box->top = 0;
	box->width = 0;
	box->height = 0;
}

/* Draws the start hint into a picture of its rectangle. */
void
zbl_menu_hint_draw(
	struct zbl_canvas *canvas,
	uint32_t width,
	uint32_t height,
	int on_picture,
	unsigned done,
	unsigned whole)
{
	(void)canvas;
	(void)width;
	(void)height;
	(void)on_picture;
	(void)done;
	(void)whole;
}
