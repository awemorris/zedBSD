/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window's menu (kl_window_set_menu): the compositor's System Menu on
 * zedBSD, the button at the title bar's left on Windows.  It offers what the
 * browser does: File (New Tab, Reopen Closed Tab, Close, Quit), Edit (Copy,
 * Paste), View (Reload, Zoom In, Zoom Out, Actual Size, Full Screen), Go
 * (Back, Forward) and Help (About).  The zoom items carry no shortcut: a page,
 * a map or a PDF's viewer may use Control with the plus, the minus or the zero
 * itself, and the view asks the window to zoom only when nothing took it.
 *
 * New Tab, Reopen Closed Tab, Close, Quit and Full Screen carry a shortcut
 * (Ctrl+T, Ctrl+Shift+T, Ctrl+W, Ctrl+Q and F11): a shortcut of a menu is taken by the compositor, or by Windows' window,
 * before the page, so the other items have none and a page that carries out
 * its own Ctrl+C, Ctrl+V or Ctrl+R keeps them.  F11 is the way back from full
 * screen on Windows; a compositor that takes it for that itself (as zedBSD's
 * does) takes it before the menu, so it is carried out once.  F10 is the
 * compositor's in a window with a menu: it opens the first menu.
 *
 * Back, Forward and Reload are the titlebar's own actions, so that their
 * greyed state is shared with its controls (titlebar.c tells it, and
 * window.c gives their choices to the titlebar).  The other items' actions
 * (SHELL_MENU_ACTION and after) are queued here for the main loop, which
 * carries them out on the view shown then; nothing here keeps a view.
 *
 * The menu over the page (shell_menu_context) is a context menu at the point
 * pressed: Cut, Copy, Paste and, below a separator, Select All, those that
 * cannot be done now greyed.  Its actions are its own, so greying one leaves
 * the window menu's Copy and Paste as they are.  The keys its rows name are
 * only shown: the compositor matches keys against the window's menu and not
 * a context menu, so Ctrl+C and the rest still reach the page.
 *
 * A compositor without the System Menu leaves the window without a menu.
 */

#include "shell/internal.h"

#include <browser/browser.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The submenus. */
#define MENU_FILE		1U
#define MENU_EDIT		2U
#define MENU_VIEW		3U
#define MENU_GO			4U
#define MENU_HELP		5U

/* The items. */
#define MENU_CLOSE		10U
#define MENU_QUIT		11U
#define MENU_TAB_NEW		12U
#define MENU_TAB_REOPEN		13U
#define MENU_COPY		20U
#define MENU_PASTE		21U
#define MENU_RELOAD		30U
#define MENU_FULLSCREEN		31U
#define MENU_ZOOM_IN		32U
#define MENU_ZOOM_OUT		33U
#define MENU_ZOOM_NONE		34U
#define MENU_BACK		40U
#define MENU_FORWARD		41U
#define MENU_ABOUT		50U

/* The keysym of F11, the shortcut of Full Screen. */
#define MENU_KEY_F11		0xffc8U

/* The menu's table: the titlebar's actions for Back, Forward and Reload, and the menu's own for the rest. */
static const struct kl_menu_entry menu_items[] = {
	{ MENU_FILE, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "File", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_TAB_NEW, MENU_FILE, KL_MENU_ITEM_NORMAL, "New Tab", SHELL_MENU_ACTION + SHELL_MENU_TAB_NEW, KL_MENU_ROLE_NONE, KL_MENU_CTRL, 't' },
	{ MENU_TAB_REOPEN, MENU_FILE, KL_MENU_ITEM_NORMAL, "Reopen Closed Tab", SHELL_MENU_ACTION + SHELL_MENU_TAB_REOPEN, KL_MENU_ROLE_NONE, KL_MENU_CTRL | KL_MENU_SHIFT, 't' },
	{ MENU_CLOSE, MENU_FILE, KL_MENU_ITEM_NORMAL, "Close", SHELL_MENU_ACTION + SHELL_MENU_CLOSE, KL_MENU_ROLE_CLOSE, KL_MENU_CTRL, 'w' },
	{ MENU_QUIT, MENU_FILE, KL_MENU_ITEM_NORMAL, "Quit " SHELL_MENU_NAME, SHELL_MENU_ACTION + SHELL_MENU_QUIT, KL_MENU_ROLE_QUIT, KL_MENU_CTRL, 'q' },
	{ MENU_EDIT, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "Edit", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_COPY, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Copy", SHELL_MENU_ACTION + SHELL_MENU_COPY, KL_MENU_ROLE_COPY, 0U, 0U },
	{ MENU_PASTE, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Paste", SHELL_MENU_ACTION + SHELL_MENU_PASTE, KL_MENU_ROLE_PASTE, 0U, 0U },
	{ MENU_VIEW, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "View", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_RELOAD, MENU_VIEW, KL_MENU_ITEM_NORMAL, "Reload", SHELL_TITLEBAR_ACTION + SHELL_CONTROL_RELOAD, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_ZOOM_IN, MENU_VIEW, KL_MENU_ITEM_NORMAL, "Zoom In", SHELL_MENU_ACTION + SHELL_MENU_ZOOM_IN, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_ZOOM_OUT, MENU_VIEW, KL_MENU_ITEM_NORMAL, "Zoom Out", SHELL_MENU_ACTION + SHELL_MENU_ZOOM_OUT, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_ZOOM_NONE, MENU_VIEW, KL_MENU_ITEM_NORMAL, "Actual Size", SHELL_MENU_ACTION + SHELL_MENU_ZOOM_NONE, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_FULLSCREEN, MENU_VIEW, KL_MENU_ITEM_CHECKBOX, "Full Screen", SHELL_MENU_ACTION + SHELL_MENU_FULLSCREEN, KL_MENU_ROLE_FULLSCREEN, 0U, MENU_KEY_F11 },
	{ MENU_GO, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "Go", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_BACK, MENU_GO, KL_MENU_ITEM_NORMAL, "Back", SHELL_TITLEBAR_ACTION + SHELL_CONTROL_BACK, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_FORWARD, MENU_GO, KL_MENU_ITEM_NORMAL, "Forward", SHELL_TITLEBAR_ACTION + SHELL_CONTROL_FORWARD, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_HELP, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "Help", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_ABOUT, MENU_HELP, KL_MENU_ITEM_NORMAL, "About " SHELL_MENU_NAME, SHELL_MENU_ACTION + SHELL_MENU_ABOUT, KL_MENU_ROLE_ABOUT, 0U, 0U }
};

/* The menu over the page: the three edits of the clipboard, and Select All below a separator. */
static const struct kl_menu_entry context_items[] = {
	{ 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Cut", SHELL_MENU_ACTION + SHELL_MENU_CONTEXT_CUT, KL_MENU_ROLE_NONE, KL_MENU_CTRL, 'x' },
	{ 2U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Copy", SHELL_MENU_ACTION + SHELL_MENU_CONTEXT_COPY, KL_MENU_ROLE_NONE, KL_MENU_CTRL, 'c' },
	{ 3U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Paste", SHELL_MENU_ACTION + SHELL_MENU_CONTEXT_PASTE, KL_MENU_ROLE_NONE, KL_MENU_CTRL, 'v' },
	{ 4U, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 5U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Select All", SHELL_MENU_ACTION + SHELL_MENU_CONTEXT_ALL, KL_MENU_ROLE_NONE, KL_MENU_CTRL, 'a' }
};

/* The edit each action of the menu over the page carries out; an action is greyed when its edit cannot be done. */
static const struct {
	uint32_t action;
	unsigned edit;
} context_edits[] = {
	{ SHELL_MENU_ACTION + SHELL_MENU_CONTEXT_CUT, BROWSER_EDIT_CUT },
	{ SHELL_MENU_ACTION + SHELL_MENU_CONTEXT_COPY, BROWSER_EDIT_COPY },
	{ SHELL_MENU_ACTION + SHELL_MENU_CONTEXT_PASTE, BROWSER_EDIT_PASTE },
	{ SHELL_MENU_ACTION + SHELL_MENU_CONTEXT_ALL, BROWSER_EDIT_SELECT_ALL }
};

/* The page's zooms in percent, from the smallest to the largest, which a step moves along. */
static const unsigned zoom_steps[] = { 50U, 67U, 75U, 80U, 90U, 100U, 110U, 125U, 150U, 175U, 200U, 250U, 300U };

/*
 * Gives the window its menu, showing whether it is fullscreen; the window
 * gives the menu what is chosen in it.
 *
 * Returns 0, or an errno value (ENOTSUP for a compositor without the System
 * Menu), after which the window has no menu.
 */
int
shell_menu_open(
	struct shell_menu *menu,
	struct shell_window *window,
	int fullscreen)
{
	int error;

	/* Nothing yet, and nothing told. */
	memset(menu, 0, sizeof(*menu));

	/* The menu, as a table. */
	error = kl_window_set_menu(window->kui, menu_items, sizeof(menu_items) / sizeof(menu_items[0]));
	if (error != 0)
		return error;

	/* The window's choices come here from now on, and the state it shows is told. */
	menu->kui = window->kui;
	window->menu = menu;
	shell_menu_refresh(menu, fullscreen);

	/* Succeeded: the menu is the compositor's to show. */
	return 0;
}

/*
 * Tells the menu whether the window is fullscreen (the Full Screen item's
 * check), when that differs from what was told last.
 */
void
shell_menu_refresh(
	struct shell_menu *menu,
	int fullscreen)
{
	unsigned state;
	int checked;
	int error;

	/* Without a menu nothing is told. */
	if (menu->kui == NULL)
		return;

	/* The same state as told before is not told again. */
	checked = 0;
	if (fullscreen)
		checked = 1;
	if (menu->sent && checked == menu->fullscreen)
		return;

	/* The item's check. */
	state = 0U;
	if (checked)
		state = KL_ACTION_CHECKED;
	error = kl_window_set_action_state(menu->kui, SHELL_MENU_ACTION + SHELL_MENU_FULLSCREEN, state);
	if (error != 0 && error != ENOTSUP) {
		printf("ZBROWSER ERROR menu-state error=%d\n", error);
		fflush(stdout);
	}

	/* Told. */
	menu->sent = 1;
	menu->fullscreen = checked;
}

/*
 * Shows the menu over the page at a point of the window, for the window's
 * last press, with the edits that cannot be carried out now (those not among
 * edits, BROWSER_EDIT_*) greyed.
 *
 * Returns 0, or an errno value (ENOTSUP without the window's menu or without
 * context menus), after which no menu is shown.
 */
int
shell_menu_context(
	struct shell_menu *menu,
	unsigned edits,
	int x,
	int y)
{
	unsigned state;
	size_t index;
	int error;

	/* Without the window's menu nothing chosen would come back. */
	if (menu->kui == NULL)
		return ENOTSUP;

	/* Each edit's row, greyed where it cannot be done now. */
	for (index = 0U; index < sizeof(context_edits) / sizeof(context_edits[0]); index++) {
		state = KL_ACTION_DISABLED;
		if ((edits & context_edits[index].edit) != 0U)
			state = 0U;
		error = kl_window_set_action_state(menu->kui, context_edits[index].action, state);
		if (error != 0)
			return error;
	}

	/* The rows, at the point. */
	error = kl_window_popup_menu(menu->kui, context_items, sizeof(context_items) / sizeof(context_items[0]), x, y);
	if (error != 0)
		return error;

	/* Succeeded: the menu is the compositor's to show. */
	return 0;
}

/*
 * Queues what was chosen in the menu (an action of SHELL_MENU_ACTION and
 * after) for the main loop; a full queue drops it.
 */
void
shell_menu_post(
	struct shell_menu *menu,
	const struct kl_window_event *event)
{
	/* Only the menu's own actions, and only while there is room. */
	if (event->code <= SHELL_MENU_ACTION)
		return;
	if (menu->event_count == SHELL_MENU_EVENTS)
		return;

	/* The item, at the end of the queue. */
	menu->events[menu->event_count] = event->code - SHELL_MENU_ACTION;
	menu->event_count++;
}

/*
 * Takes the oldest choice of the menu not yet carried out (a SHELL_MENU_*);
 * returns 1, or 0 when none waits.
 */
int
shell_menu_take(
	struct shell_menu *menu,
	uint32_t *item)
{
	/* Nothing waits. */
	if (menu->event_count == 0U)
		return 0;

	/* The oldest leaves the queue. */
	*item = menu->events[0];
	menu->event_count--;
	memmove(menu->events, menu->events + 1, menu->event_count * sizeof(menu->events[0]));

	/* Succeeded: a choice to carry out. */
	return 1;
}

/*
 * Takes the menu away (before the window goes).
 */
void
shell_menu_close(
	struct shell_menu *menu)
{
	/* The window's menu, where there is one, and nothing is left. */
	if (menu->kui != NULL)
		(void)kl_window_set_menu(menu->kui, NULL, 0U);
	memset(menu, 0, sizeof(*menu));
}

/*
 * Gives the page's zoom in percent after a step from zoom: to the next larger
 * of the steps (1), the next smaller (-1) or the page's own size (0).  A step
 * past an end keeps zoom.
 */
unsigned
shell_zoom_next(
	unsigned zoom,
	int step)
{
	size_t index;
	size_t count;

	/* The page's own size. */
	if (step == 0)
		return SHELL_ZOOM_OWN;

	/* The first step larger, or the last one smaller. */
	count = sizeof(zoom_steps) / sizeof(zoom_steps[0]);
	if (step > 0) {
		for (index = 0; index < count; index++) {
			if (zoom_steps[index] > zoom)
				return zoom_steps[index];
		}
	} else {
		for (index = count; index > 0U; index--) {
			if (zoom_steps[index - 1U] < zoom)
				return zoom_steps[index - 1U];
		}
	}

	/* At an end. */
	return zoom;
}
