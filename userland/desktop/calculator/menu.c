/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calculator's menus: File, Edit, View and History in the compositor's
 * System Menu, the Basic, Scientific and History buttons in its titlebar, Copy, Copy Expression and
 * Paste in the context menu, and Copy, Copy Expression, Insert and Delete in
 * the context menu of a calculation of the history.  The compositor chooses an
 * item for its shortcut; the choice comes back as a KL_WINDOW_ACTION input.
 * A compositor without the System Menu or the titlebar leaves the calculator
 * without them, and the keys work as they do with them.
 */

#include "menu.h"

#include <keiland/keiland_tr.h>

#include <errno.h>
#include <string.h>

/* The submenus. */
#define MENU_FILE		1U
#define MENU_EDIT		2U
#define MENU_VIEW		3U
#define MENU_HISTORY		4U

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
#define MENU_SHOW_HISTORY	50U
#define MENU_HISTORY_LINE	51U
#define MENU_CLEAR_HISTORY	52U
#define MENU_KEEP_HISTORY	53U

/* The items of the context menu. */
#define MENU_CONTEXT_COPY	40U
#define MENU_CONTEXT_EXPRESSION	41U
#define MENU_CONTEXT_PASTE	42U

/* The items of a calculation's context menu. */
#define MENU_ROW_COPY		60U
#define MENU_ROW_EXPRESSION	61U
#define MENU_ROW_INSERT		62U
#define MENU_ROW_LINE		63U
#define MENU_ROW_DELETE		64U

/* The View menu's modes. */
#define MENU_BASIC		70U
#define MENU_SCIENTIFIC		71U
#define MENU_MODE_LINE		72U

/* The titlebar's buttons; the two modes make one group. */
#define CONTROL_HISTORY		1U
#define CONTROL_BASIC		2U
#define CONTROL_SCIENTIFIC	3U
#define CONTROL_MODE_GROUP	1U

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
	{MENU_BASIC, MENU_VIEW, KL_MENU_ITEM_RADIO, "Basic", CALC_ACTION_BASIC, KL_MENU_ROLE_NONE, KL_MENU_CTRL, '1'},
	{MENU_SCIENTIFIC, MENU_VIEW, KL_MENU_ITEM_RADIO, "Scientific", CALC_ACTION_SCIENTIFIC, KL_MENU_ROLE_NONE, KL_MENU_CTRL, '2'},
	{MENU_MODE_LINE, MENU_VIEW, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_DEGREES, MENU_VIEW, KL_MENU_ITEM_RADIO, "Degrees", CALC_ACTION_DEGREES, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_RADIANS, MENU_VIEW, KL_MENU_ITEM_RADIO, "Radians", CALC_ACTION_RADIANS, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_HISTORY, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "History", 0U, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_SHOW_HISTORY, MENU_HISTORY, KL_MENU_ITEM_CHECKBOX, "Show History", CALC_ACTION_HISTORY, KL_MENU_ROLE_NONE, KL_MENU_CTRL, 'h'},
	{MENU_HISTORY_LINE, MENU_HISTORY, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_CLEAR_HISTORY, MENU_HISTORY, KL_MENU_ITEM_NORMAL, "Clear History...", CALC_ACTION_CLEAR_HISTORY, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_KEEP_HISTORY, MENU_HISTORY, KL_MENU_ITEM_CHECKBOX, "Keep History When Closed", CALC_ACTION_KEEP_HISTORY, KL_MENU_ROLE_NONE, 0U, 0U}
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
 * The context menu of a calculation of the history.
 */
static const struct kl_menu_entry menu_row_items[] = {
	{MENU_ROW_COPY, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Copy", CALC_ACTION_ROW_COPY, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_ROW_EXPRESSION, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Copy Expression", CALC_ACTION_ROW_COPY_EXPRESSION, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_ROW_INSERT, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Insert", CALC_ACTION_ROW_INSERT, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_ROW_LINE, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U},
	{MENU_ROW_DELETE, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Delete", CALC_ACTION_ROW_DELETE, KL_MENU_ROLE_NONE, 0U, 0U}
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

	/* Without the service the keys work all the same, so that is no failure. */
	if (error == ENOTSUP)
		return 0;

	/* Any other refusal is the caller's to report. */
	if (error != 0)
		return error;

	/* Succeeded: the compositor shows the menus. */
	return 0;
}

/*
 * Tells the menus what can be done now, which mode is shown, which unit the
 * angles are in and how the history stands.
 */
void
calc_menu_states(
	struct kl_window *window,
	const struct calc_engine *engine,
	const struct calc_menu_history *history,
	int scientific)
{
	unsigned states[CALC_ACTIONS];
	int can_undo;
	int can_redo;
	uint32_t action;

	/* What cannot be done now is greyed; the angle's unit and the history's choices are checked. */
	memset(states, 0, sizeof(states));
	can_undo = calc_engine_can_undo(engine);
	can_redo = calc_engine_can_redo(engine);
	if (can_undo == 0)
		states[CALC_ACTION_UNDO] = KL_ACTION_DISABLED;

	/* Nor is there a change to bring back without one taken back. */
	if (can_redo == 0)
		states[CALC_ACTION_REDO] = KL_ACTION_DISABLED;

	/* Without an answer, or one so far, there is none to copy. */
	if (engine->answered == 0 && engine->has_live == 0)
		states[CALC_ACTION_COPY] = KL_ACTION_DISABLED;

	/* An empty expression has nothing to clear. */
	if (engine->expression.count == 0)
		states[CALC_ACTION_CLEAR] = KL_ACTION_DISABLED;

	/* The mode shown. */
	if (scientific != 0)
		states[CALC_ACTION_SCIENTIFIC] = KL_ACTION_CHECKED;
	else
		states[CALC_ACTION_BASIC] = KL_ACTION_CHECKED;

	/* The unit the angles are in. */
	if (engine->unit == NUMBER_RADIANS)
		states[CALC_ACTION_RADIANS] = KL_ACTION_CHECKED;
	else
		states[CALC_ACTION_DEGREES] = KL_ACTION_CHECKED;

	/* Whether the history is shown, */
	if (history->shown != 0)
		states[CALC_ACTION_HISTORY] = KL_ACTION_CHECKED;

	/* whether it is kept when the window closes, */
	if (history->kept != 0)
		states[CALC_ACTION_KEEP_HISTORY] = KL_ACTION_CHECKED;

	/* and whether it holds anything to clear. */
	if (history->empty != 0)
		states[CALC_ACTION_CLEAR_HISTORY] = KL_ACTION_DISABLED;

	/* Each one that changed; a window without the System Menu refuses them all alike. */
	for (action = CALC_ACTION_QUIT; action < CALC_ACTIONS; action++) {
		if (menu_shown_valid != 0 && states[action] == menu_shown[action])
			continue;

		/* The window is told, and the new state remembered. */
		(void)kl_window_set_action_state(window, action, states[action]);
		menu_shown[action] = states[action];
	}

	/* The remembered states are now the window's. */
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

/*
 * Gives the window the Basic, Scientific and History buttons in the titlebar;
 * each one's state is its action's.
 */
int
calc_menu_titlebar(
	struct kl_window *window)
{
	struct kl_control_entry controls[3];
	int error;

	/* The two modes side by side, then the history, kept longest when room runs short. */
	memset(controls, 0, sizeof(controls));
	controls[0].id = CONTROL_BASIC;
	controls[0].role = KL_CONTROL_GENERIC;
	controls[0].priority = KL_PRIORITY_NORMAL;
	controls[0].group = CONTROL_MODE_GROUP;
	controls[0].label = kl_tr("Basic");
	controls[0].action = CALC_ACTION_BASIC;
	controls[1].id = CONTROL_SCIENTIFIC;
	controls[1].role = KL_CONTROL_GENERIC;
	controls[1].priority = KL_PRIORITY_NORMAL;
	controls[1].group = CONTROL_MODE_GROUP;
	controls[1].label = kl_tr("Scientific");
	controls[1].action = CALC_ACTION_SCIENTIFIC;
	controls[2].id = CONTROL_HISTORY;
	controls[2].role = KL_CONTROL_GENERIC;
	controls[2].priority = KL_PRIORITY_PRIMARY;
	controls[2].label = kl_tr("History");
	controls[2].action = CALC_ACTION_HISTORY;
	error = kl_window_set_controls(window, controls, 3U);

	/* Without the service the keys work all the same, so that is no failure. */
	if (error == ENOTSUP)
		return 0;

	/* Any other refusal is the caller's to report. */
	if (error != 0)
		return error;

	/* Succeeded: the compositor shows the buttons. */
	return 0;
}

/*
 * Opens the context menu of a calculation of the history.
 */
int
calc_menu_popup_row(
	struct kl_window *window,
	int x,
	int y)
{
	struct kl_menu_entry entries[sizeof(menu_row_items) / sizeof(menu_row_items[0])];
	int error;

	/* The items in the desktop's language. */
	memcpy(entries, menu_row_items, sizeof(menu_row_items));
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

	/* A separator has no words to translate. */
	for (index = 0U; index < count; index++) {
		if (entries[index].label[0] != '\0')
			entries[index].label = kl_tr(entries[index].label);
	}
}
