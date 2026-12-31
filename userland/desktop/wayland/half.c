/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of the window keys: Shift+Alt+Up maximizes and restores,
 * Shift+Alt+Down minimizes, Shift+Alt+Delete and Alt+F4 close, and Super+Left
 * and Super+Right put a window in a half of its output.
 */

#include "half.h"

/* The modifiers' bits the rules look at: Caps Lock and Num Lock are not. */
#define HALF_SHIFT		0x01U
#define HALF_CONTROL		0x04U
#define HALF_ALT		0x08U
#define HALF_SUPER		0x40U
#define HALF_ALTGR		0x80U
#define HALF_MODIFIERS		(HALF_SHIFT | HALF_CONTROL | HALF_ALT | HALF_SUPER | HALF_ALTGR)

/* The evdev codes of the keys of the shortcuts (the Delete of the number pad is not one). */
#define HALF_KEY_F4		62U
#define HALF_KEY_UP		103U
#define HALF_KEY_LEFT		105U
#define HALF_KEY_RIGHT		106U
#define HALF_KEY_DOWN		108U
#define HALF_KEY_DELETE		111U

/*
 * Tells what a key with the modifiers held asks of the window in front.
 * Only the modifiers of a shortcut may be held: an AltGr or a Control
 * beside them makes it another key.
 */
unsigned
kwl_half_shortcut(
	uint32_t key,
	uint32_t modifiers)
{
	uint32_t held;

	/* The modifiers held, without the locks. */
	held = modifiers & HALF_MODIFIERS;

	/* Shift and Alt: the arrows up and down, and Delete. */
	if (held == (HALF_SHIFT | HALF_ALT)) {
		if (key == HALF_KEY_UP)
			return KWL_HALF_KEY_UP;
		if (key == HALF_KEY_DOWN)
			return KWL_HALF_KEY_DOWN;
		if (key == HALF_KEY_DELETE)
			return KWL_HALF_KEY_CLOSE;
	}

	/* Super alone: the arrows to a half. */
	if (held == HALF_SUPER) {
		if (key == HALF_KEY_LEFT)
			return KWL_HALF_KEY_LEFT;
		if (key == HALF_KEY_RIGHT)
			return KWL_HALF_KEY_RIGHT;
	}

	/* Alt alone: F4, as on other desktops. */
	if (held == HALF_ALT && key == HALF_KEY_F4)
		return KWL_HALF_KEY_CLOSE;

	/* Succeeded: the key asks nothing. */
	return KWL_HALF_KEY_NONE;
}

/*
 * Tells what a window does for what a key asks of it.  A window with a
 * parent is its parent's to move.
 */
unsigned
kwl_half_action(
	const struct kwl_half_window *window,
	unsigned asked)
{
	/* A dialog stays where its parent put it. */
	if (window->child)
		return KWL_HALF_KEEP;

	/* Down puts any other window away, at any size. */
	if (asked == KWL_HALF_KEY_DOWN)
		return KWL_HALF_MINIMIZE;

	/* Left and Right: a window that can move to a half, or past the edge of its half. */
	if (asked == KWL_HALF_KEY_LEFT || asked == KWL_HALF_KEY_RIGHT) {
		if (window->fullscreen || window->fixed)
			return KWL_HALF_KEEP;
		if (asked == KWL_HALF_KEY_LEFT) {
			if (window->half == KWL_HALF_LEFT)
				return KWL_HALF_BESIDE_LEFT;
			return KWL_HALF_TO_LEFT;
		}
		if (window->half == KWL_HALF_RIGHT)
			return KWL_HALF_BESIDE_RIGHT;
		return KWL_HALF_TO_RIGHT;
	}

	/* Nothing but Up moves a window here. */
	if (asked != KWL_HALF_KEY_UP)
		return KWL_HALF_KEEP;

	/* A fullscreen window has its own ways out. */
	if (window->fullscreen)
		return KWL_HALF_KEEP;

	/* Up once more brings a maximized window back. */
	if (window->maximized)
		return KWL_HALF_FLOAT;

	/* Succeeded: a plain window fills the screen. */
	return KWL_HALF_MAXIMIZE;
}

/*
 * Gives the frame (the title bar of `title` height above the body) of a
 * window placed in the left or right half of a work area, its two halves as
 * the arrangement's side by side has them.  limits are the window's smallest
 * width and height and its largest ones (0: none).  A window smaller than its
 * half keeps to the half's outer edge, and a wider smallest size runs past
 * the middle.  Returns 0, the frame untouched, when the window fits nowhere.
 */
int
kwl_half_frame(
	const struct kwl_arrange_rect *area,
	unsigned side,
	int32_t title,
	const int32_t limits[4],
	struct kwl_arrange_rect *frame)
{
	struct kwl_arrange_rect slots[2];
	int32_t room_width;
	int32_t room_height;
	int32_t width;
	int32_t height;
	unsigned count;
	unsigned index;

	/* The two halves side by side, and the whole room they share. */
	count = kwl_arrange_slots(KWL_ARRANGE_COLUMNS, 2U, area, slots);
	if (count != 2U)
		return 0;
	room_width = slots[1].x + slots[1].width - slots[0].x;
	room_height = slots[0].height - title;

	/* The width of the side asked, kept within the window's sizes and the room. */
	index = 0U;
	if (side == KWL_HALF_RIGHT)
		index = 1U;
	width = slots[index].width;
	if (limits[2] > 0 && width > limits[2])
		width = limits[2];
	if (width < limits[0])
		width = limits[0];
	if (width > room_width)
		return 0;

	/* The height of the room, the same way. */
	height = room_height;
	if (limits[3] > 0 && height > limits[3])
		height = limits[3];
	if (height < limits[1])
		height = limits[1];
	if (height > room_height)
		return 0;

	/* The outer edge of the side, and the top. */
	frame->x = slots[0].x;
	if (side == KWL_HALF_RIGHT)
		frame->x = slots[0].x + room_width - width;
	frame->y = slots[0].y;
	frame->width = width;
	frame->height = height + title;

	/* Succeeded: the window goes there. */
	return 1;
}

/*
 * Tells which half the window dragged on the output in `slot` would go to
 * with the pointer at (x, y): a side of that output below its bar, where no
 * other output continues.  KWL_HALF_NONE anywhere else.
 */
unsigned
kwl_half_edge(
	const struct kwl_plane_rect *outputs,
	unsigned count,
	unsigned slot,
	int32_t bar,
	int32_t x,
	int32_t y)
{
	const struct kwl_plane_rect *output;
	int32_t right;
	int beyond;

	/* An output shown. */
	if (slot >= count || outputs[slot].width == 0U || outputs[slot].height == 0U)
		return KWL_HALF_NONE;
	output = &outputs[slot];

	/* Below its bar, and not below its bottom. */
	if (y < output->y + bar || y >= output->y + (int32_t)output->height)
		return KWL_HALF_NONE;

	/* At the left side, with no output past it at that height. */
	if (x < output->x + KWL_HALF_EDGE) {
		beyond = kwl_plane_at(outputs, count, output->x - 1, y);
		if (beyond < 0)
			return KWL_HALF_LEFT;
	}

	/* The same at the right side. */
	right = output->x + (int32_t)output->width;
	if (x >= right - KWL_HALF_EDGE) {
		beyond = kwl_plane_at(outputs, count, right, y);
		if (beyond < 0)
			return KWL_HALF_RIGHT;
	}

	/* Succeeded: the pointer asks no half. */
	return KWL_HALF_NONE;
}
