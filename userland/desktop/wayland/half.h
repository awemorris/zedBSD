/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of the window keys (half.c): which key asks what of the window
 * in front, and what the window does then.
 *
 * It knows nothing of the compositor: the caller hands it a key with the
 * modifiers held and what the window is, and acts on the answer
 * (half-shell.c).  So the host test runs it alone.
 */

#ifndef KWL_HALF_H
#define KWL_HALF_H

#include "arrange.h"
#include "plane.h"

#include <stdint.h>

/* The halves of an output (0: none, as a new window starts). */
#define KWL_HALF_NONE		0U
#define KWL_HALF_LEFT		1U
#define KWL_HALF_RIGHT		2U

/* How near a side of its output the pointer of a dragged window is to put the window in that half (pixels). */
#define KWL_HALF_EDGE		8

/* What a key with its modifiers asks of the window in front. */
#define KWL_HALF_KEY_NONE	0U
#define KWL_HALF_KEY_CLOSE	1U
#define KWL_HALF_KEY_UP		2U
#define KWL_HALF_KEY_DOWN	3U
#define KWL_HALF_KEY_LEFT	4U
#define KWL_HALF_KEY_RIGHT	5U

/* What the window does then. */
#define KWL_HALF_KEEP		0U
#define KWL_HALF_MAXIMIZE	1U
#define KWL_HALF_FLOAT		2U
#define KWL_HALF_MINIMIZE	3U
#define KWL_HALF_TO_LEFT	4U
#define KWL_HALF_TO_RIGHT	5U
#define KWL_HALF_BESIDE_LEFT	6U
#define KWL_HALF_BESIDE_RIGHT	7U

/*
 * A window as the rule sees it: docked, over the whole output, one with a
 * parent, one of a fixed size, and the half of the output it is in now
 * (KWL_HALF_NONE for a window at a place of its own).
 */
struct kwl_half_window {
	unsigned maximized;
	unsigned fullscreen;
	unsigned child;
	unsigned fixed;
	unsigned half;
};

unsigned kwl_half_shortcut(uint32_t key, uint32_t modifiers);
unsigned kwl_half_action(const struct kwl_half_window *window, unsigned asked);
unsigned kwl_half_edge(const struct kwl_plane_rect *outputs, unsigned count, unsigned slot, int32_t bar, int32_t x, int32_t y);
int kwl_half_frame(const struct kwl_arrange_rect *area, unsigned side, int32_t title, const int32_t limits[4], struct kwl_arrange_rect *frame);

#endif
