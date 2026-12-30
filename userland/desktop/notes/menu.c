/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The menus of Notes: File, Edit, Page, Tool and View (Edit's images and text
 * of the PDF, and Tool's Select and Text).
 *
 * The compositor draws them from the table given to libkeiland's window
 * (kl_window_set_menu; the System Menu) and runs their shortcuts: a
 * shortcut's key is the menu's and does not reach the window, so the keys
 * Notes handles itself (main.c) are the ones without a menu item and every
 * key when there is no System Menu.  A choice arrives among the window's
 * inputs as a KL_WINDOW_ACTION input and waits in the window's queue for the
 * main loop; the state shown is the actions'.
 *
 * A press of the right button opens a context menu of top-level items
 * (kl_window_popup_menu): of what is chosen, of the page, or of the open text
 * box.  Its items are the menus' actions, so that its choices and its greyed
 * items are theirs.
 *
 * The shortcuts are the standard ones: Ctrl+N a new page, Ctrl+Shift+N a new
 * note, Ctrl+O open, Ctrl+S save, Ctrl+Shift+S save as, Ctrl+W close, Ctrl+Z
 * undo, Ctrl+Shift+Z redo (Ctrl+Y too, as a key of Notes'), Page Up and Page
 * Down the previous and next page, F11 fullscreen.
 */

#include "app.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The top-level items. */
#define MENU_FILE		1U
#define MENU_EDIT		2U
#define MENU_PAGE		3U
#define MENU_TOOL		4U
#define MENU_VIEW		5U

/* File. */
#define MENU_NEW_PAGE		10U
#define MENU_OPEN		11U
#define MENU_SAVE		12U
#define MENU_FILE_LINE		13U
#define MENU_CLOSE		14U
#define MENU_SAVE_AS		15U
#define MENU_SAVE_CLEAN		16U
#define MENU_OPEN_CLEAN		17U
#define MENU_NEW_NOTE		18U
#define MENU_RECENT		19U

/* Edit (the images of the PDF). */
#define MENU_UNDO		20U
#define MENU_REDO		21U
#define MENU_EDIT_LINE		22U
#define MENU_INSERT_IMAGE	23U
#define MENU_REPLACE_IMAGE	24U
#define MENU_DELETE_OBJECT	25U
#define MENU_RESET_OBJECT	26U
#define MENU_EDIT_TEXT		27U
#define MENU_CUT		60U
#define MENU_COPY		61U
#define MENU_PASTE		62U
#define MENU_SELECT_ALL		63U
#define MENU_EDIT_LINE_2	64U

/* Page. */
#define MENU_PREVIOUS_PAGE	30U
#define MENU_NEXT_PAGE		31U
#define MENU_PAGE_LINE		32U
#define MENU_DELETE_PAGE	33U

/* Tool. */
#define MENU_PEN		40U
#define MENU_HIGHLIGHTER	41U
#define MENU_ERASER		42U
#define MENU_SELECT		43U
#define MENU_TEXT		44U

/* The brush, the pencil, the watercolour and the fill. */
#define MENU_BRUSH		45U
#define MENU_PENCIL		46U
#define MENU_WATERCOLOR		47U
#define MENU_FILL		48U

/* View. */
#define MENU_FULLSCREEN		50U
#define MENU_ZOOM_IN		51U
#define MENU_ZOOM_OUT		52U
#define MENU_ZOOM_WHOLE		53U
#define MENU_VIEW_LINE		54U

/* File > Open Recent's items: one a recent notebook, or a greyed line. */
#define MENU_RECENT_FIRST	70U
#define MENU_RECENT_NONE	80U

/* The items of the context menu of what is chosen (menus of their own; the IDs of the three do not meet). */
#define CONTEXT_CUT		100U
#define CONTEXT_COPY		101U
#define CONTEXT_PASTE		102U
#define CONTEXT_CHOSEN_LINE	103U
#define CONTEXT_EDIT_TEXT	104U
#define CONTEXT_REPLACE_IMAGE	105U
#define CONTEXT_RESET_OBJECT	106U
#define CONTEXT_CHOSEN_LINE_2	107U
#define CONTEXT_DELETE_OBJECT	108U

/* The items of the context menu of the page. */
#define CONTEXT_UNDO		110U
#define CONTEXT_REDO		111U
#define CONTEXT_PAGE_LINE	112U
#define CONTEXT_PAGE_PASTE	113U
#define CONTEXT_SELECT_ALL	114U
#define CONTEXT_PAGE_LINE_2	115U
#define CONTEXT_INSERT_IMAGE	116U

/* The items of the context menu of the text box. */
#define CONTEXT_BOX_CUT		120U
#define CONTEXT_BOX_COPY	121U
#define CONTEXT_BOX_PASTE	122U
#define CONTEXT_BOX_SELECT_ALL	123U

/* The keysyms of the shortcuts' keys that are not letters. */
#define MENU_KEY_PAGE_UP	0xff55U
#define MENU_KEY_PAGE_DOWN	0xff56U
#define MENU_KEY_F11		0xffc8U
#define MENU_KEY_PLUS		0x2bU
#define MENU_KEY_MINUS		0x2dU
#define MENU_KEY_ZERO		0x30U

/* The menus, in the order they are shown. */
static const struct kl_menu_entry menu_items[] = {
	{ MENU_FILE, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "File", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_NEW_NOTE, MENU_FILE, KL_MENU_ITEM_NORMAL, "New Note", NOTES_ACTION_NEW_NOTE, KL_MENU_ROLE_NONE, KL_MENU_CTRL | KL_MENU_SHIFT, 'n' },
	{ MENU_NEW_PAGE, MENU_FILE, KL_MENU_ITEM_NORMAL, "New Page", NOTES_ACTION_NEW_PAGE, KL_MENU_ROLE_NEW, KL_MENU_CTRL, 'n' },
	{ MENU_OPEN, MENU_FILE, KL_MENU_ITEM_NORMAL, "Open...", NOTES_ACTION_OPEN, KL_MENU_ROLE_OPEN, KL_MENU_CTRL, 'o' },
	{ MENU_RECENT, MENU_FILE, KL_MENU_ITEM_SUBMENU, "Open Recent", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_SAVE, MENU_FILE, KL_MENU_ITEM_NORMAL, "Save", NOTES_ACTION_SAVE, KL_MENU_ROLE_SAVE, KL_MENU_CTRL, 's' },
	{ MENU_SAVE_AS, MENU_FILE, KL_MENU_ITEM_NORMAL, "Save As...", NOTES_ACTION_SAVE_AS, KL_MENU_ROLE_NONE, KL_MENU_CTRL | KL_MENU_SHIFT, 's' },
	{ MENU_SAVE_CLEAN, MENU_FILE, KL_MENU_ITEM_NORMAL, "Save Clean Copy...", NOTES_ACTION_SAVE_CLEAN, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_OPEN_CLEAN, MENU_FILE, KL_MENU_ITEM_NORMAL, "Open Clean Copy", NOTES_ACTION_OPEN_CLEAN, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_FILE_LINE, MENU_FILE, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_CLOSE, MENU_FILE, KL_MENU_ITEM_NORMAL, "Close", NOTES_ACTION_CLOSE, KL_MENU_ROLE_CLOSE, KL_MENU_CTRL, 'w' },
	{ MENU_EDIT, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "Edit", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_UNDO, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Undo", NOTES_ACTION_UNDO, KL_MENU_ROLE_UNDO, KL_MENU_CTRL, 'z' },
	{ MENU_REDO, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Redo", NOTES_ACTION_REDO, KL_MENU_ROLE_REDO, KL_MENU_CTRL | KL_MENU_SHIFT, 'z' },
	{ MENU_EDIT_LINE, MENU_EDIT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_CUT, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Cut", NOTES_ACTION_CUT, KL_MENU_ROLE_CUT, KL_MENU_CTRL, 'x' },
	{ MENU_COPY, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Copy", NOTES_ACTION_COPY, KL_MENU_ROLE_COPY, KL_MENU_CTRL, 'c' },
	{ MENU_PASTE, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Paste", NOTES_ACTION_PASTE, KL_MENU_ROLE_PASTE, KL_MENU_CTRL, 'v' },
	{ MENU_SELECT_ALL, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Select All", NOTES_ACTION_SELECT_ALL, KL_MENU_ROLE_SELECT_ALL, KL_MENU_CTRL, 'a' },
	{ MENU_EDIT_LINE_2, MENU_EDIT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_EDIT_TEXT, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Edit Text", NOTES_ACTION_EDIT_TEXT, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_INSERT_IMAGE, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Insert Image...", NOTES_ACTION_INSERT_IMAGE, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_REPLACE_IMAGE, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Replace Image...", NOTES_ACTION_REPLACE_IMAGE, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_DELETE_OBJECT, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Delete", NOTES_ACTION_DELETE_OBJECT, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_RESET_OBJECT, MENU_EDIT, KL_MENU_ITEM_NORMAL, "Reset", NOTES_ACTION_RESET_OBJECT, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_PAGE, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "Page", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_PREVIOUS_PAGE, MENU_PAGE, KL_MENU_ITEM_NORMAL, "Previous Page", NOTES_ACTION_PREVIOUS_PAGE, KL_MENU_ROLE_NONE, 0U, MENU_KEY_PAGE_UP },
	{ MENU_NEXT_PAGE, MENU_PAGE, KL_MENU_ITEM_NORMAL, "Next Page", NOTES_ACTION_NEXT_PAGE, KL_MENU_ROLE_NONE, 0U, MENU_KEY_PAGE_DOWN },
	{ MENU_PAGE_LINE, MENU_PAGE, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_DELETE_PAGE, MENU_PAGE, KL_MENU_ITEM_NORMAL, "Delete Page", NOTES_ACTION_DELETE_PAGE, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_TOOL, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "Tool", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_PEN, MENU_TOOL, KL_MENU_ITEM_RADIO, "Pen", NOTES_ACTION_PEN, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_HIGHLIGHTER, MENU_TOOL, KL_MENU_ITEM_RADIO, "Marker", NOTES_ACTION_HIGHLIGHTER, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_BRUSH, MENU_TOOL, KL_MENU_ITEM_RADIO, "Brush", NOTES_ACTION_BRUSH, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_PENCIL, MENU_TOOL, KL_MENU_ITEM_RADIO, "Pencil", NOTES_ACTION_PENCIL, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_WATERCOLOR, MENU_TOOL, KL_MENU_ITEM_RADIO, "Watercolor", NOTES_ACTION_WATERCOLOR, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_FILL, MENU_TOOL, KL_MENU_ITEM_RADIO, "Fill", NOTES_ACTION_FILL, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_ERASER, MENU_TOOL, KL_MENU_ITEM_RADIO, "Eraser", NOTES_ACTION_ERASER, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_SELECT, MENU_TOOL, KL_MENU_ITEM_RADIO, "Select", NOTES_ACTION_SELECT, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_TEXT, MENU_TOOL, KL_MENU_ITEM_RADIO, "Text", NOTES_ACTION_TEXT, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_VIEW, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "View", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_ZOOM_IN, MENU_VIEW, KL_MENU_ITEM_NORMAL, "Zoom In", NOTES_ACTION_ZOOM_IN, KL_MENU_ROLE_ZOOM_IN, KL_MENU_CTRL, MENU_KEY_PLUS },
	{ MENU_ZOOM_OUT, MENU_VIEW, KL_MENU_ITEM_NORMAL, "Zoom Out", NOTES_ACTION_ZOOM_OUT, KL_MENU_ROLE_ZOOM_OUT, KL_MENU_CTRL, MENU_KEY_MINUS },
	{ MENU_ZOOM_WHOLE, MENU_VIEW, KL_MENU_ITEM_NORMAL, "Whole Page", NOTES_ACTION_ZOOM_WHOLE, KL_MENU_ROLE_NONE, KL_MENU_CTRL, MENU_KEY_ZERO },
	{ MENU_VIEW_LINE, MENU_VIEW, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ MENU_FULLSCREEN, MENU_VIEW, KL_MENU_ITEM_CHECKBOX, "Full Screen", NOTES_ACTION_FULLSCREEN, KL_MENU_ROLE_FULLSCREEN, 0U, MENU_KEY_F11 }
};

/* The context menu of what is chosen (strokes, or an object of the PDF). */
static const struct kl_menu_entry chosen_items[] = {
	{ CONTEXT_CUT, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Cut", NOTES_ACTION_CUT, KL_MENU_ROLE_CUT, 0U, 0U },
	{ CONTEXT_COPY, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Copy", NOTES_ACTION_COPY, KL_MENU_ROLE_COPY, 0U, 0U },
	{ CONTEXT_PASTE, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Paste", NOTES_ACTION_PASTE, KL_MENU_ROLE_PASTE, 0U, 0U },
	{ CONTEXT_CHOSEN_LINE, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ CONTEXT_EDIT_TEXT, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Edit Text", NOTES_ACTION_EDIT_TEXT, KL_MENU_ROLE_NONE, 0U, 0U },
	{ CONTEXT_REPLACE_IMAGE, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Replace Image...", NOTES_ACTION_REPLACE_IMAGE, KL_MENU_ROLE_NONE, 0U, 0U },
	{ CONTEXT_RESET_OBJECT, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Reset", NOTES_ACTION_RESET_OBJECT, KL_MENU_ROLE_NONE, 0U, 0U },
	{ CONTEXT_CHOSEN_LINE_2, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ CONTEXT_DELETE_OBJECT, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Delete", NOTES_ACTION_DELETE_OBJECT, KL_MENU_ROLE_NONE, 0U, 0U }
};

/* The context menu of the page. */
static const struct kl_menu_entry page_items[] = {
	{ CONTEXT_UNDO, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Undo", NOTES_ACTION_UNDO, KL_MENU_ROLE_UNDO, 0U, 0U },
	{ CONTEXT_REDO, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Redo", NOTES_ACTION_REDO, KL_MENU_ROLE_REDO, 0U, 0U },
	{ CONTEXT_PAGE_LINE, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ CONTEXT_PAGE_PASTE, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Paste", NOTES_ACTION_PASTE, KL_MENU_ROLE_PASTE, 0U, 0U },
	{ CONTEXT_SELECT_ALL, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Select All", NOTES_ACTION_SELECT_ALL, KL_MENU_ROLE_SELECT_ALL, 0U, 0U },
	{ CONTEXT_PAGE_LINE_2, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ CONTEXT_INSERT_IMAGE, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Insert Image...", NOTES_ACTION_INSERT_IMAGE, KL_MENU_ROLE_NONE, 0U, 0U }
};

/* The context menu of the open text box. */
static const struct kl_menu_entry box_items[] = {
	{ CONTEXT_BOX_CUT, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Cut", NOTES_ACTION_CUT, KL_MENU_ROLE_CUT, 0U, 0U },
	{ CONTEXT_BOX_COPY, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Copy", NOTES_ACTION_COPY, KL_MENU_ROLE_COPY, 0U, 0U },
	{ CONTEXT_BOX_PASTE, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Paste", NOTES_ACTION_PASTE, KL_MENU_ROLE_PASTE, 0U, 0U },
	{ CONTEXT_BOX_SELECT_ALL, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Select All", NOTES_ACTION_SELECT_ALL, KL_MENU_ROLE_SELECT_ALL, 0U, 0U }
};

static int menu_send(struct notes_window *window);
static void menu_translate(struct kl_menu_entry *entries, size_t count);
static void menu_action_state(struct notes_window *window, uint32_t action, int enabled, int checked);
static int menu_is(uint32_t tool, uint32_t action);

/*
 * Gives the compositor the window's menus.
 *
 * Returns 0, or an errno value (ENOTSUP without the System Menu, when the
 * keys of main.c are the only shortcuts).
 */
int
notes_menu_open(
	struct notes_window *window)
{
	int error;

	/* The table and the recent notebooks, shown on the window. */
	error = menu_send(window);
	if (error != 0)
		return error;

	/* Succeeded: the compositor shows the menus. */
	window->menu_shown = 1;
	return 0;
}

/*
 * Shows a state in the menus: Undo and Redo enabled, the images' and the
 * pages' items, the tool's radio item and Fullscreen checked.
 */
void
notes_menu_refresh(
	struct notes_window *window,
	const struct notes_ui_state *state)
{
	int earlier;
	int later;

	/* Nothing to show without a menu. */
	if (!window->menu_shown)
		return;

	/* Undo and Redo while the history allows, and the images' items while they can do something. */
	menu_action_state(window, NOTES_ACTION_UNDO, state->can_undo, 0);
	menu_action_state(window, NOTES_ACTION_REDO, state->can_redo, 0);
	menu_action_state(window, NOTES_ACTION_INSERT_IMAGE, state->can_insert, 0);
	menu_action_state(window, NOTES_ACTION_REPLACE_IMAGE, state->can_replace, 0);
	menu_action_state(window, NOTES_ACTION_DELETE_OBJECT, state->selected, 0);
	menu_action_state(window, NOTES_ACTION_RESET_OBJECT, state->can_reset, 0);
	menu_action_state(window, NOTES_ACTION_EDIT_TEXT, state->can_edit_text, 0);
	menu_action_state(window, NOTES_ACTION_CUT, state->can_copy, 0);
	menu_action_state(window, NOTES_ACTION_COPY, state->can_copy, 0);
	menu_action_state(window, NOTES_ACTION_PASTE, state->can_paste, 0);
	menu_action_state(window, NOTES_ACTION_SELECT_ALL, state->can_select_all, 0);
	menu_action_state(window, NOTES_ACTION_OPEN_CLEAN, state->can_open_clean, 0);

	/* Zoom In always (the most the device holds is not known before); out and back while zoomed. */
	menu_action_state(window, NOTES_ACTION_ZOOM_IN, 1, 0);
	menu_action_state(window, NOTES_ACTION_ZOOM_OUT, state->zoomed, 0);
	menu_action_state(window, NOTES_ACTION_ZOOM_WHOLE, state->zoomed, 0);

	/* The page before and the page after, when there are such pages. */
	earlier = 0;
	if (state->page > 0U)
		earlier = 1;
	later = 0;
	if (state->page + 1U < state->page_count)
		later = 1;
	menu_action_state(window, NOTES_ACTION_PREVIOUS_PAGE, earlier, 0);
	menu_action_state(window, NOTES_ACTION_NEXT_PAGE, later, 0);
	menu_action_state(window, NOTES_ACTION_DELETE_PAGE, state->can_delete_page, 0);

	/* The tool's radio item, and Fullscreen. */
	menu_action_state(window, NOTES_ACTION_PEN, 1, menu_is(state->tool, NOTES_ACTION_PEN));
	menu_action_state(window, NOTES_ACTION_HIGHLIGHTER, 1, menu_is(state->tool, NOTES_ACTION_HIGHLIGHTER));
	menu_action_state(window, NOTES_ACTION_BRUSH, 1, menu_is(state->tool, NOTES_ACTION_BRUSH));
	menu_action_state(window, NOTES_ACTION_PENCIL, 1, menu_is(state->tool, NOTES_ACTION_PENCIL));
	menu_action_state(window, NOTES_ACTION_WATERCOLOR, 1, menu_is(state->tool, NOTES_ACTION_WATERCOLOR));
	menu_action_state(window, NOTES_ACTION_FILL, 1, menu_is(state->tool, NOTES_ACTION_FILL));
	menu_action_state(window, NOTES_ACTION_ERASER, 1, menu_is(state->tool, NOTES_ACTION_ERASER));
	menu_action_state(window, NOTES_ACTION_SELECT, 1, menu_is(state->tool, NOTES_ACTION_SELECT));
	menu_action_state(window, NOTES_ACTION_TEXT, 1, menu_is(state->tool, NOTES_ACTION_TEXT));
	menu_action_state(window, NOTES_ACTION_FULLSCREEN, 1, state->fullscreen);
}

/*
 * Shows the recent notebooks in File > Open Recent, named by their file
 * names: a path that is gone (present 0) is greyed, and with none a greyed
 * line says so.
 */
void
notes_menu_recent(
	struct notes_window *window,
	const char *const *paths,
	const int *present,
	unsigned count)
{
	struct kl_menu_entry *entry;
	const char *name;
	const char *slash;
	unsigned index;
	int error;

	/* An item a notebook, newest first. */
	window->recent_count = 0U;
	for (index = 0; index < count && index < NOTES_RECENT_MAX; index++) {
		name = paths[index];
		slash = strrchr(name, '/');
		if (slash != NULL && slash[1] != '\0')
			name = slash + 1;
		entry = &window->recent[window->recent_count];
		memset(entry, 0, sizeof(*entry));
		entry->id = MENU_RECENT_FIRST + index;
		entry->parent = MENU_RECENT;
		entry->type = KL_MENU_ITEM_NORMAL;
		entry->label = name;
		entry->action = NOTES_ACTION_RECENT + index;
		entry->role = KL_MENU_ROLE_NONE;
		window->recent_count++;
		menu_action_state(window, entry->action, present[index], 0);
	}

	/* No recent notebook: a greyed line says so. */
	if (window->recent_count == 0U) {
		entry = &window->recent[0];
		memset(entry, 0, sizeof(*entry));
		entry->id = MENU_RECENT_NONE;
		entry->parent = MENU_RECENT;
		entry->type = KL_MENU_ITEM_NORMAL;
		entry->label = "No Recent Notes";
		entry->action = NOTES_ACTION_RECENT_NONE;
		entry->role = KL_MENU_ROLE_NONE;
		window->recent_count = 1U;
		menu_action_state(window, NOTES_ACTION_RECENT_NONE, 0, 0);
	}

	/* The menu with them; a compositor without the System Menu has none to show. */
	if (!window->menu_shown)
		return;
	error = menu_send(window);
	if (error != 0) {
		printf("NOTES MENU recent-failed error=%d\n", error);
		return;
	}

	/* The log says how many are shown. */
	printf("NOTES MENU recent count=%u\n", count);
}

/*
 * Queues a choice of the menus (a KL_WINDOW_ACTION input of the window:
 * its action and the item's ID) for the main loop.
 */
void
notes_menu_chosen(
	struct notes_window *window,
	const struct kl_window_event *event)
{
	/* The log line the tests read. */
	printf("NOTES MENU item=%d action=%u\n", (int)event->id, event->code);
	fflush(stdout);

	/* A full queue drops the choice. */
	if (window->action_count >= NOTES_ACTIONS)
		return;

	/* Succeeded: the choice waits for the main loop. */
	window->actions[window->action_count] = event->code;
	window->action_count++;
}

/*
 * Opens a context menu (NOTES_CONTEXT_*) at a place of the window, for its
 * last press.  A menu still open is replaced; a compositor without the System
 * Menu opens none, and the log says so.
 */
void
notes_menu_context(
	struct notes_window *window,
	unsigned which,
	int x,
	int y)
{
	struct kl_menu_entry words[sizeof(chosen_items) / sizeof(chosen_items[0]) +
				   sizeof(page_items) / sizeof(page_items[0]) +
				   sizeof(box_items) / sizeof(box_items[0])];
	const struct kl_menu_entry *entries;
	size_t count;
	int error;

	/* The items of the menu asked for. */
	switch (which) {
	case NOTES_CONTEXT_CHOSEN:
		entries = chosen_items;
		count = sizeof(chosen_items) / sizeof(chosen_items[0]);
		break;
	case NOTES_CONTEXT_BOX:
		entries = box_items;
		count = sizeof(box_items) / sizeof(box_items[0]);
		break;
	default:
		entries = page_items;
		count = sizeof(page_items) / sizeof(page_items[0]);
		break;
	}

	/* The items in the desktop's language. */
	memcpy(words, entries, count * sizeof(words[0]));
	menu_translate(words, count);

	/* The compositor shows it at the press. */
	error = kl_window_popup_menu(window->kui, words, count, x, y);
	if (error != 0) {
		printf("NOTES MENU context failed errno=%d\n", error);
		fflush(stdout);
		return;
	}

	/* The log line the tests read. */
	printf("NOTES MENU context=%u x=%d y=%d\n", which, x, y);
	fflush(stdout);
}

/*
 * Takes the menus away.
 */
void
notes_menu_close(
	struct notes_window *window)
{
	/* The window's menu, where shown. */
	if (window->menu_shown)
		(void)kl_window_set_menu(window->kui, NULL, 0U);
	window->menu_shown = 0;
}

/* Sends the table with File > Open Recent's items (their parent is Open Recent); libkeiland sends what changed. */
static int
menu_send(
	struct notes_window *window)
{
	struct kl_menu_entry entries[sizeof(menu_items) / sizeof(menu_items[0]) + NOTES_RECENT_MAX];
	size_t count;
	int error;

	/* The table, then the recent notebooks' items. */
	count = sizeof(menu_items) / sizeof(menu_items[0]);
	memcpy(entries, menu_items, sizeof(menu_items));
	memcpy(entries + count, window->recent, sizeof(window->recent[0]) * window->recent_count);
	menu_translate(entries, count);

	/* The notebooks' names are the user's; only the line that says there are none is Notes' own. */
	if (window->recent_count != 0U && entries[count].id == MENU_RECENT_NONE)
		menu_translate(entries + count, 1U);
	count += window->recent_count;

	/* Shown on the window. */
	error = kl_window_set_menu(window->kui, entries, count);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Puts each label of a menu's items in the desktop's language; a separator has none. */
static void
menu_translate(
	struct kl_menu_entry *entries,
	size_t count)
{
	size_t index;

	/* Each item's word. */
	for (index = 0; index < count; index++) {
		if (entries[index].label[0] != '\0')
			entries[index].label = kl_tr(entries[index].label);
	}
}

/* Sets an action's state (enabled, checked) in the window's menu. */
static void
menu_action_state(
	struct notes_window *window,
	uint32_t action,
	int enabled,
	int checked)
{
	unsigned state;

	/* The bits. */
	state = 0U;
	if (!enabled)
		state |= KL_ACTION_DISABLED;
	if (checked)
		state |= KL_ACTION_CHECKED;

	/* Kept by the window for its menu. */
	(void)kl_window_set_action_state(window->kui, action, state);
}

/* Tells whether the tool chosen is the one an item stands for (1) or not (0). */
static int
menu_is(
	uint32_t tool,
	uint32_t action)
{
	/* The item's tool. */
	if (tool == action)
		return 1;

	/* Another tool. */
	return 0;
}
