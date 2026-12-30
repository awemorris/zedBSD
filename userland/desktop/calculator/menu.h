/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calculator's menus in the compositor's System Menu, and the context
 * menu of the expression and the answer.
 */

#ifndef CALCULATOR_MENU_H
#define CALCULATOR_MENU_H

#include "engine.h"

#include <keiland/keiland.h>

/* The actions of the menus, as a KL_WINDOW_ACTION input's code. */
enum calc_action {
	CALC_ACTION_QUIT = 1,
	CALC_ACTION_UNDO,
	CALC_ACTION_REDO,
	CALC_ACTION_COPY,
	CALC_ACTION_COPY_EXPRESSION,
	CALC_ACTION_PASTE,
	CALC_ACTION_CLEAR,
	CALC_ACTION_DEGREES,
	CALC_ACTION_RADIANS,
	CALC_ACTIONS
};

/* Gives the window its menus in the desktop's language.  Returns 0 (also without a System Menu) or an errno value. */
int calc_menu_send(struct kl_window *window);

/* Tells the menus the calculator's state, when it differs from what they show. */
void calc_menu_states(struct kl_window *window, const struct calc_engine *engine);

/* Opens the context menu at (x, y) of the window, in pixels, for its last press.  Returns 0 or an errno value. */
int calc_menu_popup(struct kl_window *window, int x, int y);

#endif
