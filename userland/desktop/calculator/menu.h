/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calculator's menus in the compositor's System Menu, the titlebar's
 * Basic, Scientific and History buttons, and the context menus of the
 * expression and the answer and of a calculation of the history.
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
	CALC_ACTION_HISTORY,
	CALC_ACTION_CLEAR_HISTORY,
	CALC_ACTION_KEEP_HISTORY,
	CALC_ACTION_ROW_COPY,
	CALC_ACTION_ROW_COPY_EXPRESSION,
	CALC_ACTION_ROW_INSERT,
	CALC_ACTION_ROW_DELETE,
	CALC_ACTION_BASIC,
	CALC_ACTION_SCIENTIFIC,
	CALC_ACTIONS
};

/* What the menus show of the history. */
struct calc_menu_history {
	int shown;
	int kept;
	int empty;
};

/* Gives the window its menus in the desktop's language.  Returns 0 (also without a System Menu) or an errno value. */
int calc_menu_send(struct kl_window *window);

/* Tells the menus the calculator's mode and state and the history's, when they differ from what they show. */
void calc_menu_states(struct kl_window *window, const struct calc_engine *engine, const struct calc_menu_history *history, int scientific);

/* Gives the window the titlebar's Basic, Scientific and History buttons.  Returns 0 (also without a titlebar) or an errno value. */
int calc_menu_titlebar(struct kl_window *window);

/* Opens the context menu at (x, y) of the window, in pixels, for its last press.  Returns 0 or an errno value. */
int calc_menu_popup(struct kl_window *window, int x, int y);

/* Opens the context menu of a calculation of the history, as calc_menu_popup. */
int calc_menu_popup_row(struct kl_window *window, int x, int y);

#endif
