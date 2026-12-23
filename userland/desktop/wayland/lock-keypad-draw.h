/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The drawing of the PIN's keypad (lock-keypad-draw.c), apart from its layout
 * (lock-keypad.c) so that every screen that shows the keypad draws it the
 * same way.
 */

#ifndef KWL_LOCK_KEYPAD_DRAW_H
#define KWL_LOCK_KEYPAD_DRAW_H

#include "lock-keypad.h"

struct kwl_list;
struct kwl_server;

/*
 * Draws a keypad laid out by kwl_keypad_layout, in the output's logical
 * places: each key frosted, lighter under the pointer (a finger moves it),
 * Shift tinted while it holds, everything at opacity (0 to 1).
 */
void kwl_keypad_draw(struct kwl_server *server, struct kwl_list *command, const struct kwl_keypad *pad, const struct kwl_keypad_key *keys, size_t count,
    float opacity);

#endif
