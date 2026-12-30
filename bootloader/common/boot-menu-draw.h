/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Drawing the loader menu and the start hint into pictures in memory.
 *
 * Every size is a share of a base width, the smaller of the screen's width and
 * its height times 16 / 9, but never below 1,185: a wide screen and a tall one
 * look like an ordinary one, and the smallest screen keeps readable text.  A
 * hundredth of that share is the unit the sizes are given in.
 *
 * Nothing here calls the firmware or a C library.
 */

#ifndef KERN_BOOTLOADER_BOOT_MENU_DRAW_H
#define KERN_BOOTLOADER_BOOT_MENU_DRAW_H

#include <stdint.h>

#include "bootloader/common/boot-menu.h"
#include "bootloader/common/canvas.h"

/* A rectangle of the screen. */
struct zbl_menu_box {
	int left;
	int top;
	int width;
	int height;
};

/* The pixels of hundredths of a hundredth of the base width, rounded. */
int zbl_menu_pixels(uint32_t width, uint32_t height, unsigned hundredths);

/* Draws the menu's whole screen; the picture is at least 640x400. */
void zbl_menu_draw(const struct zbl_menu *menu, struct zbl_canvas *canvas);

/* Finds the rectangle of a screen of width x height the start hint takes. */
void zbl_menu_hint_box(uint32_t width, uint32_t height, struct zbl_menu_box *box);

/* Draws the start hint into a picture of exactly that rectangle, over what the picture holds. */
void zbl_menu_hint_draw(struct zbl_canvas *canvas, uint32_t width, uint32_t height, int on_picture, unsigned done, unsigned whole);

#endif
