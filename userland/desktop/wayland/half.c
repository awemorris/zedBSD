/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of the window keys: Shift+Alt+Up maximizes and restores,
 * Shift+Alt+Down minimizes, and Shift+Alt+Delete and Alt+F4 close.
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
