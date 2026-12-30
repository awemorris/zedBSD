/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calculator's menus: File, Edit and View in the compositor's System Menu,
 * and Copy, Copy Expression and Paste in the context menu.  The compositor
 * chooses an item for its shortcut; the choice comes back as a
 * KL_WINDOW_ACTION input.  A compositor without the System Menu leaves the
 * calculator without menus, and the keys work as they do with them.
 */

#include "menu.h"

#include <keiland/keiland_tr.h>

#include <errno.h>
#include <string.h>

/* The submenus. */
#define MENU_FILE		1U
#define MENU_EDIT		2U
#define MENU_VIEW		3U

/* The items. */
#define MENU_QUIT		10U
#define MENU_UNDO		20U
#define MENU_REDO		21U
#define MENU_EDIT_LINE		22U
#define MENU_COPY		23U
#define MENU_COPY_EXPRESSION	24U
#define MENU_PASTE		25U
#define MENU_EDIT_LINE_2	26U
#define MENU_CLEAR		27U
#define MENU_DEGREES		30U
#define MENU_RADIANS		31U

/* The items of the context menu. */
#define MENU_CONTEXT_COPY	40U
#define MENU_CONTEXT_EXPRESSION	41U
#define MENU_CONTEXT_PASTE	42U

/*
 * The window's menus, in the order they are shown.
 */
static const struct kl_menu_entry menu_items[] = {
	{MENU_FILE, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "File", 0U, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_QUIT, MENU_FILE, KL_MENU_ITEM_NORMAL, "Quit Calculator", CALC_ACTION_QUIT, KL_MENU_ROLE_QUIT, KL_MENU_CTRL, 'q'},
	{MENU_EDIT, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "Edit", 0U, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_UNDO, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Undo", CALC_ACTION_UNDO, KL_MENU_ROLE_UNDO, KL_MENU_CTRL, 'z'},
	{MENU_REDO, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Redo", CALC_ACTION_REDO, KL_MENU_ROLE_REDO, KL_MENU_CTRL | KL_MENU_SHIFT, 'z'},
	{MENU_EDIT_LINE, MENU_EDIT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_COPY, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Copy", CALC_ACTION_COPY, KL_MENU_ROLE_COPY, KL_MENU_CTRL, 'c'},
	{MENU_COPY_EXPRESSION, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Copy Expression", CALC_ACTION_COPY_EXPRESSION, KL_MENU_ROLE_NONE, KL_MENU_CTRL | KL_MENU_SHIFT, 'c'},
	{MENU_PASTE, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Paste", CALC_ACTION_PASTE, KL_MENU_ROLE_PASTE, KL_MENU_CTRL, 'v'},
	{MENU_EDIT_LINE_2, MENU_EDIT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_CLEAR, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Clear", CALC_ACTION_CLEAR, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_VIEW, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "View", 0U, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_DEGREES, MENU_VIEW, KL_MENU_ITEM_RADIO, "Degrees", CALC_ACTION_DEGREES, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_RADIANS, MENU_VIEW, KL_MENU_ITEM_RADIO, "Radians", CALC_ACTION_RADIANS, KL_MENU_ROLE_NONE, 0U, 0U}
};

/*
 * The context menu of the expression and the answer.
 */
static const struct kl_menu_entry menu_context_items[] = {
	{MENU_CONTEXT_COPY, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Copy", CALC_ACTION_COPY, KL_MENU_ROLE_COPY, 0U, 0U},
	{MENU_CONTEXT_EXPRESSION, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Copy Expression", CALC_ACTION_COPY_EXPRESSION, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_CONTEXT_PASTE, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Paste", CALC_ACTION_PASTE, KL_MENU_ROLE_PASTE, 0U, 0U}
};

/*
 * The actions' states the window was told, so that only changes are sent.
 */
static unsigned menu_shown[CALC_ACTIONS];
static int menu_shown_valid;

static void menu_translate(struct kl_menu_entry *entries, size_t count);

/*
 * Gives the window its menus; their states are told again after.
 */
int
calc_menu_send(
	struct kl_window *window)
{
	struct kl_menu_entry entries[sizeof(menu_items) / sizeof(menu_items[0])];
	int error;

	/* The table in the desktop's language. */
	memcpy(entries, menu_items, sizeof(menu_items));
	menu_translate(entries, sizeof(entries) / sizeof(entries[0]));
	menu_shown_valid = 0;
	error = kl_window_set_menu(window, entries, sizeof(entries) / sizeof(entries[0]));
	if (error == ENOTSUP)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: the compositor shows the menus. */
	return 0;
}

/*
 * Tells the menus what can be done now and which unit the angles are in.
 */
void
calc_menu_states(
	struct kl_window *window,
	const struct calc_engine *engine)
{
	unsigned states[CALC_ACTIONS];
	int can_undo;
	int can_redo;
	uint32_t action;

	/* What cannot be done now is greyed; the angle's unit is checked. */
	memset(states, 0, sizeof(states));
	can_undo = calc_engine_can_undo(engine);
	can_redo = calc_engine_can_redo(engine);
	if (can_undo == 0)
		states[CALC_ACTION_UNDO] = KL_ACTION_DISABLED;
	if (can_redo == 0)
		states[CALC_ACTION_REDO] = KL_ACTION_DISABLED;
	if (engine->answered == 0 && engine->has_live == 0)
		states[CALC_ACTION_COPY] = KL_ACTION_DISABLED;
	if (engine->expression.count == 0)
		states[CALC_ACTION_CLEAR] = KL_ACTION_DISABLED;
	if (engine->unit == NUMBER_RADIANS)
		states[CALC_ACTION_RADIANS] = KL_ACTION_CHECKED;
	else
		states[CALC_ACTION_DEGREES] = KL_ACTION_CHECKED;

	/* Each one that changed; a window without the System Menu refuses them all alike. */
	for (action = CALC_ACTION_QUIT; action < CALC_ACTIONS; action++) {
		if (menu_shown_valid != 0 && states[action] == menu_shown[action])
			continue;
		(void)kl_window_set_action_state(window, action, states[action]);
		menu_shown[action] = states[action];
	}
	menu_shown_valid = 1;
}

/*
 * Opens the context menu at a place of the window.
 */
int
calc_menu_popup(
	struct kl_window *window,
	int x,
	int y)
{
	struct kl_menu_entry entries[sizeof(menu_context_items) / sizeof(menu_context_items[0])];
	int error;

	/* The items in the desktop's language. */
	memcpy(entries, menu_context_items, sizeof(menu_context_items));
	menu_translate(entries, sizeof(entries) / sizeof(entries[0]));
	error = kl_window_popup_menu(window, entries, sizeof(entries) / sizeof(entries[0]), x, y);
	if (error != 0)
		return error;

	/* Succeeded: the menu is open. */
	return 0;
}

/* Puts each label of a menu's items in the desktop's language; a separator has none. */
static void
menu_translate(
	struct kl_menu_entry *entries,
	size_t count)
{
	size_t index;

	for (index = 0U; index < count; index++) {
		if (entries[index].label[0] != '\0')
			entries[index].label = kl_tr(entries[index].label);
	}
}
