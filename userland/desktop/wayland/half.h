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

#include <stdint.h>

/* What a key with its modifiers asks of the window in front. */
#define KWL_HALF_KEY_NONE	0U
#define KWL_HALF_KEY_CLOSE	1U
#define KWL_HALF_KEY_UP		2U
#define KWL_HALF_KEY_DOWN	3U

/* What the window does then. */
#define KWL_HALF_KEEP		0U
#define KWL_HALF_MAXIMIZE	1U
#define KWL_HALF_FLOAT		2U
#define KWL_HALF_MINIMIZE	3U

/* A window as the rule sees it: docked, over the whole output, and one with a parent. */
struct kwl_half_window {
	unsigned maximized;
	unsigned fullscreen;
	unsigned child;
};

unsigned kwl_half_shortcut(uint32_t key, uint32_t modifiers);
unsigned kwl_half_action(const struct kwl_half_window *window, unsigned asked);

#endif
