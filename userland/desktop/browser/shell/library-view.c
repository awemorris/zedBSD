/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The library's window (see library-view.h): the left panel (library-side.c),
 * whose width the person chooses by dragging the gap beside it, and the right
 * panel with a search field and what the left one chose.  A window narrower
 * than 480 has no left panel; a button beside the search changes between the
 * history and the bookmarks.
 *
 * In the history the pages visited stand newest first under a heading for each
 * day.  Each page shows the time, the title and, when there is room, the host.
 * In the bookmarks a folder's folders and pages stand in their order, and
 * words searched find them in every folder.
 *
 * The rows are built again when the words searched change or new visits are
 * taken; a frame draws only the rows that show.  Enter or the down arrow in
 * the search move the keyboard to the first page; Enter, a double click or a
 * finger's tap on a page open it.  Delete removes the chosen row's visits (a
 * page's on its day, or a heading's whole day), and the right button or a
 * long press on a row opens its menu, which also removes a whole site.  The
 * list changes only when the history is read again after a removal.
 *
 * A bookmark opens as a page of the history does; a folder opens into the
 * list.  F2 or "Edit..." in a row's menu edits the chosen one, and "New
 * Folder" beside the search adds one to the folder shown.  Delete removes the
 * chosen bookmark or folder, asking first for a folder that holds something;
 * "Move To..." moves it to another folder, and Alt with an arrow one step among
 * the items of its folder.  The menu of a folder of the left panel renames,
 * removes or adds to it.  A change is asked of the program
 * (LIBRARY_ACT_CHANGE), which answers when it is made or has failed.
 *
 * "Clear History..." beside the search puts a card in place of the search and
 * the list, which asks how far back to clear (the last hour at first); what
 * is not drawn takes no input, so that the rows wait behind it unused.
 */

#include "shell/library-view.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The panel: its distance from the window's edges and its corner. */
#define LIBRARY_MARGIN		8
#define LIBRARY_PANEL_RADIUS	16

/* The room the list keeps beside its rows for the scroll bar. */
#define LIBRARY_ROW_BAR		8

/* The sizes of the text: a heading, its count, the time and host, and a title. */
#define LIBRARY_TEXT_HEADING	14U
#define LIBRARY_TEXT_SMALL	13U
#define LIBRARY_TEXT_TITLE	14U

/* The room at a row's ends, the space between its parts, and the globe's size. */
#define LIBRARY_ROW_PAD		8
#define LIBRARY_ICON_SIZE	16

/* Below this width inside the panel no host is drawn, and a host takes at most this share of it. */
#define LIBRARY_HOST_ROOM	420
#define LIBRARY_HOST_SHARE	30

/* The room of the words of a day. */
#define LIBRARY_WORDS_MAX	128U

/* The left panel: its width when not chosen, the least and most it is dragged to, the least the right one keeps, the width below which it is not shown, and the gap on glass. */
#define LIBRARY_SIDE_DEFAULT	200
#define LIBRARY_SIDE_MIN	120
#define LIBRARY_SIDE_MAX	360
#define LIBRARY_MAIN_LEAST	300
#define LIBRARY_COMPACT		480
#define LIBRARY_GLASS_GAP	8

/* The key F, which goes to the search with Control, and F2, which edits. */
#define LIBRARY_KEY_F		33U
#define LIBRARY_KEY_F2		60U

/* The index kl_list_begin gives its own widget, which the keyboard reaches. */
#define LIBRARY_LIST_SELF	0xffffffffU

/* Where the parts of the right panel stand, in units. */
struct library_layout {
	struct kl_rect panel;
	struct kl_rect toggle;		/* History or Bookmarks, without the left panel */
	struct kl_rect search;
	struct kl_rect button;		/* Clear History... in the history, New Folder in the bookmarks */
	struct kl_rect more;		/* the menu of the bookmarks' file, at the right (none in the history) */
	struct kl_rect list;
};

static void view_columns(const struct library_view *view, int width, int height, int gap, struct kl_rect *side, struct kl_rect *panel);
static void view_layout(const struct library_view *view, const struct kl_style *style, int width, int height, struct library_layout *layout);
static void view_side(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height);
static void view_toggle(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *rect);
static int view_searching(const struct library_view *view);
static size_t view_count(const struct library_view *view);
static const struct bookmark *view_item(const struct library_view *view, long index);
static int view_shown_build(struct library_view *view);
static void view_top(struct library_view *view);
static void view_row_bookmark(const struct kl_style *style, const struct bookmark *item, const struct kl_rect *row, int inner, kl_color ink, int selected);
static int view_row_host(const struct kl_style *style, const char *url, int inner, int end, int baseline, kl_color color);
static void view_clear_button(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *rect);
static void view_folder_button(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *rect);
static void view_message_line(const struct library_view *view, const struct kl_style *style, const struct library_layout *layout);
static void view_more_button(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *rect, struct library_act *act);
static void view_target_check(struct library_view *view);
static int view_list_focused(const struct kl_ui *ui);
static size_t view_menu_bookmark(struct library_view *view, struct kl_menu_entry *rows);
static size_t view_menu_folder(struct library_view *view, struct kl_menu_entry *rows);
static void view_menu_side(struct library_view *view, unsigned item);
static const struct bookmark *view_chosen(const struct library_view *view);
static void view_remove(struct library_view *view, uint32_t id, long row);
static int view_step(struct library_view *view, int down);
static void view_change(struct library_view *view, struct library_act *act);
static void view_search(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *rect, uint64_t now_us);
static void view_rebuild(struct library_view *view, uint64_t now_us);
static long view_first_page(const struct library_view *view);
static void view_to_list(struct library_view *view, struct kl_ui *ui, uint64_t now_us);
static void view_list(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *rect, int inner, struct library_act *act);
static void view_row_heading(const struct library_view *view, const struct kl_style *style, const struct library_row *entry, const struct kl_rect *row, kl_color ink, int selected);
static void view_row_page(const struct library_view *view, const struct kl_style *style, const struct library_row *entry, const struct kl_rect *row, int inner, kl_color ink, int selected);
static const char *view_status(const struct library_view *view);
static void view_message(const struct kl_style *style, const struct kl_rect *area, const char *message);
static void view_day_words(char *out, size_t size, int64_t day_ms, int64_t now_ms);
static void view_clock_words(char *out, size_t size, int64_t when_ms);
static void view_act(struct library_view *view, long index, enum library_act_kind kind, struct library_act *act);
static void view_erase(struct library_view *view, long index, struct library_act *act);
static void view_erase_site(struct library_view *view, struct library_act *act);
static void view_select_after(struct library_view *view);
static void view_context_take(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, struct library_act *act);
static void view_menu_row(struct kl_menu_entry *rows, size_t index, unsigned type, const char *label, unsigned action);

/* The English names of the months, translated with the context "month". */
static const char *const view_months[12] = {
	"Jan", "Feb", "Mar", "Apr", "May", "Jun",
	"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

/* The left panel, whose width is kept from one run to the next. */
static const struct pn_spec view_pane_specs[1] = {
	{ "browser.pane.library", PN_LEFT, LIBRARY_SIDE_MIN, LIBRARY_SIDE_MAX }
};

/*
 * Sets up a view with no visits, the keyboard going to the search.
 */
int
library_view_init(
	struct library_view *view)
{
	int error;

	/* Nothing yet. */
	memset(view, 0, sizeof(*view));

	/* The list's state. */
	error = kl_list_init(&view->list);
	if (error != 0)
		return error;

	/* The list of the move sheet. */
	error = kl_list_init(&view->move_list);
	if (error != 0) {
		kl_list_release(&view->list);
		return error;
	}

	/* The left panel's scroll and its width. */
	error = kl_scroll_init(&view->side_scroll, KL_SCROLL_Y);
	if (error != 0) {
		kl_list_release(&view->move_list);
		kl_list_release(&view->list);
		return error;
	}

	/* The panes: the sidebar and the list. */
	error = pn_init(&view->panes, view_pane_specs, 1U, LIBRARY_MAIN_LEAST, LIBRARY_ID_PANES);
	if (error != 0) {
		kl_scroll_release(&view->side_scroll);
		kl_list_release(&view->move_list);
		kl_list_release(&view->list);
		return error;
	}

	/* The person starts by typing what to look for in the history. */
	view->focus_wanted = LIBRARY_ID_SEARCH;
	view->erased_row = -1;
	view->removed_row = -1;
	view->place = LIBRARY_PLACE_HISTORY;

	/* Succeeded: the view can be drawn. */
	return 0;
}

/*
 * Frees what the view holds.
 */
void
library_view_release(
	struct library_view *view)
{
	/* The scrolls, the rows, the visits and what is made of the bookmarks. */
	kl_scroll_release(&view->side_scroll);
	kl_list_release(&view->list);
	kl_list_release(&view->move_list);
	library_rows_release(&view->rows);
	history_release(&view->visits);
	free(view->shown);
	free(view->folders);
	free(view->folder_depths);
	free(view->change_url);
}

/*
 * Takes the visits of a load, building their rows for the words searched and
 * keeping the selected page.  A list the rows cannot be built of leaves the
 * old ones in place with the error.
 */
void
library_view_take(
	struct library_view *view,
	struct history_list *visits,
	int error,
	int64_t now_ms)
{
	const struct library_row *old;
	const struct library_row *row;
	const char *url;
	const char *words;
	int64_t from;
	size_t index;
	long selected;
	int history;
	int heading;
	int found;
	int failed;
	int same;

	/* While the bookmarks show, the search and the selection are theirs. */
	history = 0;
	words = NULL;
	if (view->place == LIBRARY_PLACE_HISTORY) {
		history = 1;
		words = view->search.text;
	}

	/* The page selected now, by its day and URL, which the new visits may keep. */
	url = NULL;
	from = 0;
	heading = 0;
	found = 0;
	if (history && view->list.selected >= 0 && (size_t)view->list.selected < view->rows.count) {
		old = &view->rows.rows[view->list.selected];
		url = view->visits.visits[old->visit].url;
		from = old->from_ms;
		heading = old->heading;
		found = 1;
	}

	/* The rows of the new visits; without the memory for them, the old ones stay. */
	view->loading = 0;
	if (view->reading_after)
		view->busy = 0;

	/* Builds the rows again. */
	view->redraw = 1;
	view->now_ms = now_ms;
	failed = library_rows_build(&view->rows, visits, words);
	if (failed != 0) {
		view->error = failed;
		history_release(visits);
		return;
	}

	/* The same day and page, or the same day's heading, is selected again. */
	selected = -1;
	for (index = 0U; index < view->rows.count && found; index++) {
		row = &view->rows.rows[index];
		if (row->heading != heading || row->from_ms != from)
			continue;

		/* A page is matched by its URL. */
		if (!heading) {
			same = strcmp(visits->visits[row->visit].url, url);
			if (same != 0)
				continue;
		}

		/* This row is the one that was chosen. */
		selected = (long)index;
		found = 0;
	}

	/* The view keeps the visits in place of the old ones. */
	history_release(&view->visits);
	view->visits = *visits;
	memset(visits, 0, sizeof(*visits));
	view->error = error;
	if (!history) {
		if (view->reading_after)
			view->erased_row = -1;

		/* The read after a removal has come. */
		view->reading_after = 0;
		return;
	}

	/* The chosen row follows. */
	view->list.selected = selected;

	/* After a removal the row at the same place is chosen instead. */
	if (view->reading_after)
		view_select_after(view);
}

/*
 * Takes the bookmarks, keeping the folder shown and the item selected when
 * they are still there.
 */
void
library_view_bookmarks(
	struct library_view *view,
	const struct bookmark_list *bookmarks)
{
	const struct bookmark *folder;
	const struct bookmark *item;
	size_t index;
	int failed;

	/* The new tree; a folder shown that is gone gives way to the root. */
	view->bookmarks = bookmarks;
	view->redraw = 1;
	if (view->place > 0 && bookmarks != NULL) {
		folder = bookmark_find(bookmarks, (uint32_t)view->place);
		if (folder == NULL || folder->url != NULL) {
			view->place = 0;
			view->chosen_id = 0U;
		}
	}

	/* The left panel's folders, and a sheet whose item is gone. */
	failed = library_side_build(view);
	if (failed != 0)
		view->bookmarks_error = failed;

	/* A sheet whose item is gone closes. */
	view_target_check(view);

	/* The history keeps its rows; the bookmarks are listed again. */
	if (view->place == LIBRARY_PLACE_HISTORY)
		return;

	/* Lists the folder again. */
	failed = view_shown_build(view);
	if (failed != 0)
		view->bookmarks_error = failed;

	/* The item selected before is selected again. */
	view->list.selected = -1;
	for (index = 0U; index < view->shown_count && view->chosen_id != 0U; index++) {
		item = &bookmarks->items[view->shown[index]];
		if (item->id == view->chosen_id) {
			view->list.selected = (long)index;
			break;
		}
	}
}

/*
 * Shows the history, the root of the bookmarks or a folder, from its top with
 * nothing searched.
 */
void
library_view_go(
	struct library_view *view,
	int place)
{
	int failed;

	/* The sheet and the words of the last place go; a change still asked chooses no row here. */
	view->place = place;
	view->sheet = LIBRARY_SHEET_NONE;
	view->sheet_sent = 0;
	view->removed_row = -1;
	view->message[0] = '\0';
	view->notice[0] = '\0';
	view->opening = LIBRARY_ACT_NONE;
	view->menu_wanted = 0;
	view->chosen_id = 0U;
	kl_field_set(&view->search, "");

	/* What the place holds. */
	if (place == LIBRARY_PLACE_HISTORY) {
		failed = library_rows_build(&view->rows, &view->visits, NULL);
		if (failed != 0)
			view->error = failed;
	} else {
		failed = view_shown_build(view);
		if (failed != 0)
			view->bookmarks_error = failed;
	}

	/* From its top. */
	view_top(view);
}

/*
 * Gives the URL of the page of a row.
 */
const char *
library_view_row_url(
	const struct library_view *view,
	long row)
{
	const struct library_row *entry;
	const struct bookmark *item;
	size_t count;

	/* A row there is. */
	count = view_count(view);
	if (row < 0 || (size_t)row >= count)
		return NULL;

	/* A bookmark's URL; a folder has none. */
	if (view->place != LIBRARY_PLACE_HISTORY) {
		item = view_item(view, row);
		return item->url;
	}

	/* A page of the history; a heading has none. */
	entry = &view->rows.rows[row];
	if (entry->heading)
		return NULL;

	/* Succeeded: the page. */
	return view->visits.visits[entry->visit].url;
}

/*
 * Draws one frame of the window and says what the person chose in it.
 */
void
library_view_draw(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us,
	struct library_act *act)
{
	struct library_layout layout;
	struct kl_rect all;
	struct kl_rect area;
	const char *status;
	const struct bookmark *item;
	unsigned shown;
	int normal;
	int gap;

	/* Nothing is chosen until a row says so. */
	memset(act, 0, sizeof(*act));
	view->redraw = 0;
	view->frame_us = now_us;

	/* The left panel's width for this window; a narrow one has none. */
	view->compact = 0;
	if (width < LIBRARY_COMPACT)
		view->compact = 1;

	/* The panes are apart on glass. */
	gap = 0;
	if (style->glass)
		gap = LIBRARY_GLASS_GAP;

	/* The sidebar's width, and none in a narrow window. */
	normal = LIBRARY_SIDE_DEFAULT;
	shown = 1U;
	if (view->compact)
		shown = 0U;

	/* Lays the panes out. */
	pn_layout(&view->panes, width - 2 * LIBRARY_MARGIN, gap, &normal, shown);

	/* The keyboard goes where the last change asked. */
	if (view->focus_wanted != 0U)
		kl_ui_set_focus(ui, view->focus_wanted, 0U);

	/* The focus asked for is given once. */
	view->focus_wanted = 0U;
	view_to_list(view, ui, now_us);

	/* What a key asked for is the selected row's, when there is one still, or a change it (or a menu) made. */
	if (view->opening == LIBRARY_ACT_CHANGE)
		view_change(view, act);
	else if (view->opening != LIBRARY_ACT_NONE)
		view_act(view, view->list.selected, view->opening, act);

	/* The list's act is taken once. */
	view->opening = LIBRARY_ACT_NONE;

	/* A menu asked for is the row's under its point. */
	view_context_take(view, ui, style, width, height, act);

	/* Begins the widgets' frame. */
	kl_ui_begin(ui, now_us);

	/* The window's ground: clear on glass, else the theme's. */
	all.x = 0;
	all.y = 0;
	all.width = width;
	all.height = height;
	if (style->glass)
		kl_canvas_clear(style->canvas);
	else
		kl_canvas_gradient(style->canvas, &all, style->theme->ground_top, style->theme->ground_bottom);

	/* The left panel first: what it chooses shows in the right one at once. */
	view_side(view, ui, style, width, height);

	/* The right panel; a sheet stands in it alone. */
	view_layout(view, style, width, height, &layout);
	kl_panel(style, &layout.panel, 0);
	if (view->sheet != LIBRARY_SHEET_NONE && view->sheet != LIBRARY_SHEET_DELETE) {
		library_sheet_draw(view, ui, style, &layout.panel, act);
	} else {
		/* The button that changes places without the left panel. */
		if (view->compact) {
			view_toggle(view, ui, style, &layout.toggle);
			view_layout(view, style, width, height, &layout);
		}

		/* The search at its top, and beside it the button of the place. */
		view_search(view, ui, style, &layout.search, now_us);
		if (view->place == LIBRARY_PLACE_HISTORY)
			view_clear_button(view, ui, style, &layout.button);
		else
			view_folder_button(view, ui, style, &layout.button);

		/* Bookmarks have the menu of import and export. */
		if (view->place != LIBRARY_PLACE_HISTORY)
			view_more_button(view, ui, style, &layout.more, act);

		/* Why the last removal or change failed. */
		view_message_line(view, style, &layout);

		/* A word in place of the list, or the rows. */
		status = view_status(view);
		if (status != NULL) {
			area = layout.list;
			area.width -= LIBRARY_ROW_BAR;
			view_message(style, &area, status);
		} else {
			view_list(view, ui, style, &layout.list, layout.panel.width - 2 * LIBRARY_PADDING, act);
		}
	}

	/* The gap's marks over everything, and the question before a folder goes over them. */
	pn_over(&view->panes, style);
	library_sheet_dialog(view, ui, style, &all, act);

	/* The bookmark selected, which a new reading of the bookmarks keeps. */
	view->chosen_id = 0U;
	if (view->place != LIBRARY_PLACE_HISTORY && view->list.selected >= 0 && (size_t)view->list.selected < view->shown_count) {
		item = view_item(view, view->list.selected);
		view->chosen_id = item->id;
	}

	/* The frame's end, whether something still moves, and where the keyboard is now. */
	view->typing = kl_ui_has_focus(ui, LIBRARY_ID_SEARCH, 0U);
	view->on_clear = kl_ui_has_focus(ui, LIBRARY_ID_CLEAR_OPEN, 0U);
	view->on_list = view_list_focused(ui);
	view->moving = kl_ui_end(ui, now_us);
}

/*
 * Takes a key or a long press no widget took: the down arrow moves to the
 * list, Control with F goes to the search with its words selected, Control
 * with Enter opens the selected page behind, Delete removes the selected row,
 * and a long press asks for its menu.
 */
int
library_view_key(
	struct library_view *view,
	const struct kl_event *event)
{
	const struct bookmark *item;
	long first;
	int used;

	/* A sheet takes Esc to do nothing (not while its change waits), and nothing else goes to the rows behind it. */
	if (view->sheet != LIBRARY_SHEET_NONE) {
		if (event->kind != KL_EVENT_KEY || event->code != KL_KEY_ESC || event->modifiers != 0U)
			return 0;

		/* A sheet waiting for its answer stays. */
		if (!view->sheet_sent)
			library_sheet_close(view);

		/* The key is taken. */
		return 1;
	}

	/* A finger held on a row asks for its menu. */
	if (event->kind == KL_EVENT_LONG_PRESS) {
		library_view_context(view, (int)event->x, (int)event->y);
		return 1;
	}

	/* Only a key is the view's else. */
	if (event->kind != KL_EVENT_KEY)
		return 0;

	/* Delete removes the bookmark or folder chosen in the list. */
	if (event->code == KL_KEY_DELETE && event->modifiers == 0U && view->place != LIBRARY_PLACE_HISTORY) {
		item = view_chosen(view);
		if (!view->on_list || item == NULL)
			return 0;

		/* Removes the chosen item. */
		view_remove(view, item->id, view->list.selected);
		return 1;
	}

	/* Alt with Up or Down moves it one step among the items of its folder. */
	if ((event->code == KL_KEY_UP || event->code == KL_KEY_DOWN) && event->modifiers == KL_MOD_ALT) {
		used = view_step(view, event->code == KL_KEY_DOWN);
		return used;
	}

	/* Delete removes the row chosen in the history; the search's own Delete the field takes. */
	if (event->code == KL_KEY_DELETE && event->modifiers == 0U) {
		if (view->typing || view->on_clear || view->list.selected < 0)
			return 0;

		/* Removes the chosen row. */
		view->opening = LIBRARY_ACT_ERASE;
		view->redraw = 1;
		return 1;
	}

	/* F2 edits the bookmark or folder chosen in the list. */
	if (event->code == LIBRARY_KEY_F2 && event->modifiers == 0U) {
		item = view_chosen(view);
		if (!view->on_list || item == NULL)
			return 0;

		/* Edits the chosen item. */
		library_sheet_edit(view, item->id);
		return 1;
	}

	/* The down arrow reaches the pages from the search. */
	if (event->code == KL_KEY_DOWN && event->modifiers == 0U) {
		first = view_first_page(view);
		if (first < 0)
			return 0;

		/* Down from the search goes to the first page. */
		view->to_list = 1;
		view->redraw = 1;
		return 1;
	}

	/* Control with F goes to the search, its words selected to be typed over. */
	if (event->code == LIBRARY_KEY_F && (event->modifiers & KL_MOD_CTRL) != 0U) {
		view->focus_wanted = LIBRARY_ID_SEARCH;
		view->search.anchor = 0U;
		view->search.caret = view->search.length;
		view->redraw = 1;
		return 1;
	}

	/* Enter with Control asks for the page behind; the list does not take it. */
	if (event->code != KL_KEY_ENTER && event->code != KL_KEY_KPENTER)
		return 0;

	/* Only Control opens behind. */
	if ((event->modifiers & KL_MOD_CTRL) == 0U)
		return 0;

	/* A search and no row open nothing. */
	if (view->typing || view->list.selected < 0)
		return 0;

	/* Opens the chosen page behind. */
	view->opening = LIBRARY_ACT_OPEN_BEHIND;
	view->redraw = 1;
	return 1;
}

/*
 * Gives the row under a point of a window of width by height units, or -1
 * when there is none there.
 */
long
library_view_row_at(
	const struct library_view *view,
	const struct kl_style *style,
	int width,
	int height,
	int x,
	int y)
{
	struct library_layout layout;
	const char *status;
	long index;
	size_t count;

	/* No rows while a word or a sheet stands in their place. */
	status = view_status(view);
	if (status != NULL || view->sheet != LIBRARY_SHEET_NONE)
		return -1;

	/* The point has to be inside the list, beside its scroll bar's room. */
	view_layout(view, style, width, height, &layout);
	if (x < layout.list.x || x >= layout.list.x + layout.list.width - LIBRARY_ROW_BAR)
		return -1;

	/* A point above or below the list is on no row. */
	if (y < layout.list.y || y >= layout.list.y + layout.list.height)
		return -1;

	/* The row the scroll has under it. */
	index = (long)(y - layout.list.y + (int)view->list.scroll.y) / (long)style->theme->row_height;
	count = view_count(view);
	if ((size_t)index >= count)
		return -1;

	/* Succeeded: the row under the point. */
	return index;
}

/*
 * A removal starts: its row is kept for after, and no other starts until it is
 * read.
 */
void
library_view_erasing(
	struct library_view *view,
	long index)
{
	/* The row chosen again once the history is read after it. */
	view->busy = 1;
	view->erased_row = index;
	view->reading_after = 0;
	view->message[0] = '\0';
}

/*
 * Takes the end of a removal: a failure is said under the search; a success
 * waits for the history read after it.
 */
void
library_view_erased(
	struct library_view *view,
	int error)
{
	/* A failure changed nothing. */
	view->redraw = 1;
	if (error != 0) {
		view->busy = 0;
		view->erased_row = -1;
		(void)snprintf(view->message, sizeof(view->message), "%s", kl_tr("The history could not be changed."));
		return;
	}

	/* The visits read next choose the row at the same place. */
	view->reading_after = 1;
}

/*
 * Takes the answer of the change asked: a success takes the sheet away and
 * chooses what was added; a bookmark another browser removed first leaves the
 * sheet with that said; any other failure is said in the sheet.
 */
void
library_view_answer(
	struct library_view *view,
	int error,
	uint32_t id)
{
	const struct bookmark *item;
	size_t index;
	int sent;

	/* The sheet that asked, while it still shows. */
	sent = view->sheet_sent;
	view->changing = 0;
	view->sheet_sent = 0;
	view->redraw = 1;
	if (error == ENOENT) {
		if (sent)
			library_sheet_close(view);

		/* The sheet's item has gone. */
		(void)snprintf(view->message, sizeof(view->message), "%s", kl_tr("The bookmark is no longer there."));
		return;
	}

	/* Any other failure is said. */
	if (error != 0) {
		(void)snprintf(view->message, sizeof(view->message), "%s", kl_tr("The bookmark could not be saved."));
		return;
	}

	/* Made: the sheet goes, and what was added is chosen, or the row where the item taken out was. */
	if (sent)
		library_sheet_close(view);

	/* The row where the item was taken out, or the last, is chosen. */
	if (view->removed_row >= 0 && view->shown_count > 0U) {
		view->list.selected = view->removed_row;
		if ((size_t)view->list.selected >= view->shown_count)
			view->list.selected = (long)view->shown_count - 1L;

		/* Remembers the item chosen. */
		view->chosen_id = view_item(view, view->list.selected)->id;
		view->focus_wanted = LIBRARY_ID_LIST;
	}

	/* Looks for the item made. */
	view->removed_row = -1;
	for (index = 0U; index < view->shown_count && id != 0U; index++) {
		item = view_item(view, (long)index);
		if (item->id == id) {
			view->list.selected = (long)index;
			view->chosen_id = id;
			break;
		}
	}
}

/*
 * Says what a reading of a file of bookmarks did: how many pages came in, or
 * why none did.
 */
void
library_view_imported(
	struct library_view *view,
	enum bookmark_import outcome,
	size_t imported)
{
	char number[32];
	const char *words;
	int failed;

	/* The reading is over. */
	view->choosing = 0;
	view->redraw = 1;
	view->message[0] = '\0';
	view->notice[0] = '\0';

	/* A success says how many in the ordinary ink. */
	if (outcome == BOOKMARK_IMPORTED) {
		(void)snprintf(number, sizeof(number), "%zu", imported);
		words = kl_trn("{1} bookmark was imported.", "{1} bookmarks were imported.", (unsigned long)imported);
		failed = kl_tr_format(view->notice, sizeof(view->notice), words, number, (const char *)NULL);
		if (failed != 0)
			(void)snprintf(view->notice, sizeof(view->notice), "%s bookmarks were imported.", number);

		/* The count is said. */
		return;
	}

	/* A failure says why, as the other failures are said. */
	words = kl_tr("The bookmarks could not be imported.");
	if (outcome == BOOKMARK_IMPORT_TOO_MANY)
		words = kl_tr("There are too many bookmarks in this file.");

	/* A file without bookmarks. */
	if (outcome == BOOKMARK_IMPORT_NONE)
		words = kl_tr("No bookmarks were found in this file.");

	/* A file that could not be read. */
	if (outcome == BOOKMARK_IMPORT_UNREADABLE)
		words = kl_tr("The file could not be read.");

	/* Says why. */
	(void)snprintf(view->message, sizeof(view->message), "%s", words);
}

/*
 * Says a writing of the bookmarks failed; a success says nothing.
 */
void
library_view_exported(
	struct library_view *view,
	int error)
{
	view->choosing = 0;
	view->redraw = 1;
	view->notice[0] = '\0';
	view->message[0] = '\0';
	if (error != 0)
		(void)snprintf(view->message, sizeof(view->message), "%s", kl_tr("The bookmarks could not be exported."));
}

/*
 * The person does something new: the last failure's word goes.
 */
void
library_view_quiet(
	struct library_view *view)
{
	/* Nothing said. */
	if (view->message[0] == '\0' && view->notice[0] == '\0')
		return;

	/* Takes what was said away. */
	view->message[0] = '\0';
	view->notice[0] = '\0';
	view->redraw = 1;
}

/*
 * Asks for the rows' menu at a point of the window; the next frame chooses the
 * row under it.
 */
void
library_view_context(
	struct library_view *view,
	int x,
	int y)
{
	view->menu_wanted = 1;
	view->menu_x = x;
	view->menu_y = y;
	view->redraw = 1;
}

/*
 * Writes the rows of the menu of the row chosen.
 */
size_t
library_view_menu_rows(
	struct library_view *view,
	struct kl_menu_entry *rows,
	size_t capacity)
{
	const struct library_row *entry;
	const char *host;
	char name[LIBRARY_HOST_MAX];
	size_t length;
	size_t count;
	int failed;

	/* A menu needs a row and the room for its rows. */
	if (capacity < LIBRARY_MENU_ROWS)
		return 0U;

	/* The menu of import and export. */
	if (view->menu_more) {
		view_menu_row(rows, 0U, KL_MENU_ITEM_NORMAL, kl_tr("Import..."), LIBRARY_MENU_IMPORT);
		view_menu_row(rows, 1U, KL_MENU_ITEM_NORMAL, kl_tr("Export..."), LIBRARY_MENU_EXPORT);
		return 2U;
	}

	/* The menu of a folder of the sidebar. */
	if (view->menu_side) {
		count = view_menu_folder(view, rows);
		return count;
	}

	/* The menu of a bookmark. */
	if (view->place != LIBRARY_PLACE_HISTORY) {
		count = view_menu_bookmark(view, rows);
		return count;
	}

	/* No row chosen has no menu. */
	if (view->list.selected < 0 || (size_t)view->list.selected >= view->rows.count)
		return 0U;

	/* The chosen row of the history. */
	entry = &view->rows.rows[view->list.selected];

	/* A day is removed; a page is opened, copied and removed. */
	count = 0U;
	if (!entry->heading) {
		view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Open"), LIBRARY_MENU_OPEN);
		view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Open in New Tab"), LIBRARY_MENU_OPEN_BEHIND);
		view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Copy Link"), LIBRARY_MENU_COPY);
		view_menu_row(rows, count++, KL_MENU_ITEM_SEPARATOR, "", 0U);
	}

	/* Every row can be removed. */
	view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Remove"), LIBRARY_MENU_REMOVE);

	/* A page of a host also offers to remove all of the host. */
	length = library_view_site(view, &host);
	if (length == 0U)
		return count;

	/* Keeps the host to the room of the name. */
	if (length >= sizeof(name))
		length = sizeof(name) - 1U;

	/* Copies the host. */
	memcpy(name, host, length);
	name[length] = '\0';
	failed = kl_tr_format(view->menu_label, sizeof(view->menu_label), kl_tr("Remove All from {1}"), name, (const char *)NULL);
	if (failed != 0)
		(void)snprintf(view->menu_label, sizeof(view->menu_label), "Remove All from %s", name);

	/* Adds the row that removes the whole host. */
	view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, view->menu_label, LIBRARY_MENU_REMOVE_SITE);

	/* Succeeded: how many rows. */
	return count;
}

/*
 * Carries out what the rows' menu chose, on the row chosen.
 */
void
library_view_menu(
	struct library_view *view,
	unsigned item,
	struct library_act *act)
{
	const struct bookmark *marked;

	/* Nothing until the item says so, and nothing behind a sheet. */
	memset(act, 0, sizeof(*act));
	view->redraw = 1;
	if (view->sheet != LIBRARY_SHEET_NONE)
		return;

	/* Does what the menu's row says. */
	switch (item) {
	case LIBRARY_MENU_OPEN:
		view_act(view, view->list.selected, LIBRARY_ACT_OPEN, act);
		break;
	case LIBRARY_MENU_OPEN_BEHIND:
		view_act(view, view->list.selected, LIBRARY_ACT_OPEN_BEHIND, act);
		break;
	case LIBRARY_MENU_COPY:
		view_act(view, view->list.selected, LIBRARY_ACT_COPY, act);
		break;
	case LIBRARY_MENU_REMOVE:
		view_act(view, view->list.selected, LIBRARY_ACT_ERASE, act);
		break;
	case LIBRARY_MENU_REMOVE_SITE:
		view_erase_site(view, act);
		break;
	case LIBRARY_MENU_EDIT:
	case LIBRARY_MENU_MOVE:
	case LIBRARY_MENU_DELETE:
		marked = view_chosen(view);
		if (marked == NULL)
			break;

		/* Edits, moves or removes the chosen bookmark. */
		if (item == LIBRARY_MENU_EDIT)
			library_sheet_edit(view, marked->id);
		else if (item == LIBRARY_MENU_MOVE)
			library_sheet_move(view, marked->id);
		else
			view_remove(view, marked->id, view->list.selected);

		break;
	case LIBRARY_MENU_IMPORT:
		act->kind = LIBRARY_ACT_IMPORT;
		break;
	case LIBRARY_MENU_EXPORT:
		act->kind = LIBRARY_ACT_EXPORT;
		break;
	case LIBRARY_MENU_FOLDER_RENAME:
	case LIBRARY_MENU_FOLDER_DELETE:
	case LIBRARY_MENU_FOLDER_NEW:
		view_menu_side(view, item);
		break;
	default:
		break;
	}
}

/*
 * Gives the host of the row chosen, when it is a page of one.
 */
size_t
library_view_site(
	const struct library_view *view,
	const char **host)
{
	const struct library_row *entry;
	size_t length;

	/* Only a page of the history has one. */
	if (view->place != LIBRARY_PLACE_HISTORY || view->list.selected < 0 || (size_t)view->list.selected >= view->rows.count)
		return 0U;

	/* The chosen row. */
	entry = &view->rows.rows[view->list.selected];
	if (entry->heading)
		return 0U;

	/* Succeeded: the host of its URL (0 for a file). */
	length = history_host(view->visits.visits[entry->visit].url, host);
	return length;
}

/*
 * Lists the window's glass panels for a window of width by height units.
 */
size_t
library_view_panels(
	const struct library_view *view,
	int width,
	int height,
	struct kl_glass_panel *panels,
	size_t capacity)
{
	struct kl_rect cards[LIBRARY_PANELS];
	struct kl_rect side;
	struct kl_rect panel;
	size_t count;
	size_t i;

	/* The left panel, when shown, and the right one, as a frame on glass draws them. */
	view_columns(view, width, height, LIBRARY_GLASS_GAP, &side, &panel);
	count = 0U;
	if (side.width > 0) {
		cards[count] = side;
		count++;
	}

	/* The list's panel comes last. */
	cards[count] = panel;
	count++;
	if (count > capacity)
		count = capacity;

	/* Each as glass. */
	for (i = 0U; i < count; i++) {
		memset(&panels[i], 0, sizeof(panels[i]));
		panels[i].x = cards[i].x;
		panels[i].y = cards[i].y;
		panels[i].width = cards[i].width;
		panels[i].height = cards[i].height;
		panels[i].radius = LIBRARY_PANEL_RADIUS;
		panels[i].kind = KL_GLASS_CARD;
	}

	/* Succeeded: the panels listed. */
	return count;
}

/* Places the left panel (none, of width 0, in a narrow window) and the right one beside it. */
static void
view_columns(
	const struct library_view *view,
	int width,
	int height,
	int gap,
	struct kl_rect *side,
	struct kl_rect *panel)
{
	int share;

	/* The chosen width once a frame has settled it. */
	share = 0;
	if (width >= LIBRARY_COMPACT) {
		share = LIBRARY_SIDE_DEFAULT;
		if (view->panes.has_layout)
			share = pn_width(&view->panes, 0U);
	}

	/* The left panel at the edge. */
	side->x = LIBRARY_MARGIN;
	side->y = LIBRARY_MARGIN;
	side->width = share;
	side->height = height - 2 * LIBRARY_MARGIN;

	/* The right one takes the rest. */
	panel->x = LIBRARY_MARGIN;
	if (share > 0)
		panel->x += share + gap;

	/* The list takes the rest of the window. */
	panel->y = LIBRARY_MARGIN;
	panel->width = width - LIBRARY_MARGIN - panel->x;
	panel->height = side->height;
}

/* Places the search, the buttons at its sides and the list below them, under the line of a failure. */
static void
view_layout(
	const struct library_view *view,
	const struct kl_style *style,
	int width,
	int height,
	struct library_layout *layout)
{
	struct kl_rect side;
	int gap;
	int inner;
	int left;
	int right;

	/* The right panel. */
	gap = 0;
	if (style->glass)
		gap = LIBRARY_GLASS_GAP;

	/* The two columns, and the list's inner edges. */
	view_columns(view, width, height, gap, &side, &layout->panel);
	inner = layout->panel.width - 2 * LIBRARY_PADDING;
	left = layout->panel.x + LIBRARY_PADDING;
	right = layout->panel.x + layout->panel.width - LIBRARY_PADDING;

	/* The button that changes places, without the left panel. */
	layout->toggle.x = left;
	layout->toggle.y = layout->panel.y + LIBRARY_PADDING;
	layout->toggle.width = 0;
	layout->toggle.height = style->theme->control_height;
	if (side.width == 0) {
		layout->toggle.width = style->theme->control_height;
		left += layout->toggle.width + LIBRARY_GAP;
	}

	/* At the far right of the bookmarks, the menu of their file. */
	layout->more.y = layout->toggle.y;
	layout->more.width = 0;
	layout->more.height = style->theme->control_height;
	if (view->place != LIBRARY_PLACE_HISTORY) {
		layout->more.width = style->theme->control_height;
		right -= layout->more.width;
	}

	/* Places the menu button. */
	layout->more.x = right;
	if (view->place != LIBRARY_PLACE_HISTORY)
		right -= LIBRARY_GAP;

	/* At the right, the button that asks what to clear, or that makes a folder. */
	layout->button.y = layout->toggle.y;
	layout->button.height = style->theme->control_height;
	if (view->place == LIBRARY_PLACE_HISTORY)
		layout->button.width = kl_button_width(style, kl_tr("Clear History..."));
	else
		layout->button.width = kl_button_width(style, kl_tr("New Folder"));

	/* Puts the button before the menu button. */
	layout->button.x = right - layout->button.width;
	right = layout->button.x - LIBRARY_GAP;

	/* The search in what is left of the top. */
	layout->search.x = left;
	layout->search.y = layout->toggle.y;
	layout->search.width = right - left;
	layout->search.height = style->theme->control_height;

	/* The list takes the rest; its scroll bar stands in the padding. */
	layout->list.x = layout->panel.x + LIBRARY_PADDING;
	layout->list.y = layout->search.y + layout->search.height + LIBRARY_GAP;
	if (view->message[0] != '\0' || view->notice[0] != '\0')
		layout->list.y += style->theme->row_height;

	/* The list reaches into the margin for its scroll bar. */
	layout->list.width = inner + LIBRARY_ROW_BAR;
	layout->list.height = layout->panel.y + layout->panel.height - LIBRARY_PADDING - layout->list.y;
	if (layout->list.height < 0)
		layout->list.height = 0;
}

/* Draws the left panel and the gap beside it, when the window is wide enough. */
static void
view_side(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height)
{
	struct kl_rect side;
	struct kl_rect panel;
	struct kl_rect between;
	int gap;

	/* A narrow window has none. */
	gap = 0;
	if (style->glass)
		gap = LIBRARY_GLASS_GAP;

	/* Draws the sidebar's column. */
	view_columns(view, width, height, gap, &side, &panel);
	if (side.width == 0)
		return;

	/* The panel with its rows, and the gap which the person drags. */
	kl_panel(style, &side, 0);
	library_side_draw(view, ui, style, &side);
	between.x = side.x + side.width;
	between.y = side.y;
	between.width = panel.x - between.x;
	between.height = side.height;
	pn_handle(&view->panes, ui, style, 0U, &between);
}

/* Draws the button that changes between the history and the bookmarks. */
static void
view_toggle(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *rect)
{
	enum kl_icon icon;
	int place;
	int pressed;

	/* The picture of where it goes. */
	icon = KL_ICON_FOLDER_LINE;
	place = BOOKMARK_ROOT;
	if (view->place != LIBRARY_PLACE_HISTORY) {
		icon = KL_ICON_RECENTS;
		place = LIBRARY_PLACE_HISTORY;
	}

	/* Draws the button that changes the place. */
	pressed = kl_icon_button(ui, style, LIBRARY_ID_PLACE, 0U, rect, icon, LIBRARY_ICON_SIZE, 0U);
	if (pressed)
		library_view_go(view, place);
}

/* Tells whether anything but spaces is searched for. */
static int
view_searching(
	const struct library_view *view)
{
	size_t i;

	/* Looks for a byte other than a space. */
	for (i = 0U; view->search.text[i] != '\0'; i++) {
		if (view->search.text[i] != ' ')
			return 1;
	}

	/* Nothing typed is no search. */
	return 0;
}

/* Gives how many rows the place has. */
static size_t
view_count(
	const struct library_view *view)
{
	if (view->place == LIBRARY_PLACE_HISTORY)
		return view->rows.count;

	/* Succeeded: the folder's items. */
	return view->shown_count;
}

/* Gives the bookmark or folder of a row of the bookmarks, which is one of them. */
static const struct bookmark *
view_item(
	const struct library_view *view,
	long index)
{
	return &view->bookmarks->items[view->shown[index]];
}

/*
 * Lists what the place of the bookmarks shows: the items of the folder in
 * their order, or, with words searched, every item that has them.  Returns 0
 * or ENOMEM.
 */
static int
view_shown_build(
	struct library_view *view)
{
	const struct bookmark *item;
	const char *url;
	size_t *shown;
	size_t count;
	size_t i;
	int searching;
	int matches;

	/* The old list goes. */
	free(view->shown);
	view->shown = NULL;
	view->shown_count = 0U;
	if (view->bookmarks == NULL || view->bookmarks->count == 0U)
		return 0;

	/* Room for every item. */
	shown = malloc(view->bookmarks->count * sizeof(*shown));
	if (shown == NULL)
		return ENOMEM;

	/* The folder's items, or all that have the words. */
	searching = view_searching(view);
	count = 0U;
	for (i = 0U; i < view->bookmarks->count; i++) {
		item = &view->bookmarks->items[i];
		if (searching) {
			url = "";
			if (item->url != NULL)
				url = item->url;

			/* A search looks at every bookmark's name and URL. */
			matches = library_words_match(view->search.text, item->title, url);
		} else {
			matches = 0;
			if (item->parent == (uint32_t)view->place)
				matches = 1;
		}

		/* Keeps the item. */
		if (matches) {
			shown[count] = i;
			count++;
		}
	}

	/* The view's items are the ones kept. */
	view->shown = shown;
	view->shown_count = count;

	/* Succeeded: the list is made. */
	return 0;
}

/* Reads the list from its top with nothing selected. */
static void
view_top(
	struct library_view *view)
{
	view->list.selected = -1;
	kl_scroll_move_to(&view->list.scroll, 0.0, 0.0, 0, view->frame_us);
	view->redraw = 1;
}

/* Draws "Clear History...", which asks what to clear unless there is nothing or a removal runs. */
static void
view_clear_button(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *rect)
{
	unsigned flags;
	int pressed;

	/* Faded with nothing to clear. */
	flags = 0U;
	if (view->loading || view->busy || view->visits.count == 0U)
		flags = KL_BUTTON_DISABLED;

	/* Draws the button and asks which span when pressed. */
	pressed = kl_button(ui, style, LIBRARY_ID_CLEAR_OPEN, rect, kl_tr("Clear History..."), flags);
	if (!pressed)
		return;

	/* The sheet that asks how far back. */
	library_sheet_clear(view);
}

/* Draws "New Folder", faded while the bookmarks are not read or a change waits. */
static void
view_folder_button(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *rect)
{
	unsigned flags;
	int pressed;

	/* Nothing to add to without bookmarks or while a change runs. */
	flags = 0U;
	if (view->bookmarks == NULL || view->changing)
		flags = KL_BUTTON_DISABLED;

	/* Draws the button. */
	pressed = kl_button(ui, style, LIBRARY_ID_NEW_FOLDER, rect, kl_tr("New Folder"), flags);
	if (!pressed)
		return;

	/* The sheet that names it. */
	library_sheet_folder(view, (uint32_t)view->place);
}

/* Writes why the last removal or change failed, or what a reading of a file did, in a line under the search. */
static void
view_message_line(
	const struct library_view *view,
	const struct kl_style *style,
	const struct library_layout *layout)
{
	struct kl_rect area;
	const char *words;
	kl_color ink;

	/* A failure in its own ink, else what was done; nothing to say otherwise. */
	words = view->message;
	ink = style->theme->danger;
	if (words[0] == '\0') {
		words = view->notice;
		ink = style->theme->text_secondary;
	}

	/* Nothing to say. */
	if (words[0] == '\0')
		return;

	/* The line below the search field. */
	area = layout->search;
	area.y += layout->search.height + LIBRARY_GAP;
	area.height = style->theme->row_height;
	(void)kl_text_draw_fit(style->text, style->canvas, area.x + LIBRARY_ROW_PAD, kl_text_center(LIBRARY_TEXT_TITLE, area.y, area.height),
	    words, LIBRARY_TEXT_TITLE, 0, layout->list.width - LIBRARY_ROW_BAR - 2 * LIBRARY_ROW_PAD, ink);
}

/* Draws the button whose menu reads and writes a file of bookmarks. */
static void
view_more_button(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *rect,
	struct library_act *act)
{
	unsigned flags;
	int pressed;

	/* Faded while the bookmarks are not read, a change waits or a file is in hand. */
	flags = 0U;
	if (view->bookmarks == NULL || view->changing || view->choosing)
		flags = KL_BUTTON_DISABLED;

	/* Draws the button and opens its menu when pressed. */
	pressed = kl_icon_button(ui, style, LIBRARY_ID_MORE, 0U, rect, KL_ICON_DOWN, LIBRARY_ICON_SIZE, flags);
	if (!pressed)
		return;

	/* Its menu, under it. */
	view->menu_more = 1;
	view->menu_side = 0;
	act->kind = LIBRARY_ACT_MENU;
	act->x = rect->x;
	act->y = rect->y + rect->height;
}

/* Takes away a sheet whose item (or folder to add to) the new bookmarks no longer have. */
static void
view_target_check(
	struct library_view *view)
{
	const struct bookmark *target;

	/* Only a sheet of the bookmarks, not one whose own change is awaited. */
	if (view->sheet == LIBRARY_SHEET_NONE || view->sheet == LIBRARY_SHEET_CLEAR || view->sheet_sent)
		return;

	/* The bookmarks' root is always there. */
	if (view->target == BOOKMARK_ROOT && view->bookmarks != NULL)
		return;

	/* Finds the folder the sheet is about. */
	target = NULL;
	if (view->bookmarks != NULL)
		target = bookmark_find(view->bookmarks, view->target);

	/* One still there keeps the sheet. */
	if (target != NULL)
		return;

	/* Another browser removed it. */
	library_sheet_close(view);
	(void)snprintf(view->message, sizeof(view->message), "%s", kl_tr("The bookmark is no longer there."));
}

/* Tells whether the list has the keyboard: as itself, or as a row it was given to. */
static int
view_list_focused(
	const struct kl_ui *ui)
{
	int focused;

	/* The list has the keyboard when it or its rows have it. */
	focused = kl_ui_has_focus(ui, LIBRARY_ID_LIST, LIBRARY_LIST_SELF);
	if (focused)
		return 1;

	/* The list itself. */
	focused = kl_ui_has_focus(ui, LIBRARY_ID_LIST, 0U);

	/* Succeeded: whether it has it. */
	return focused;
}

/* The rows of the menu of the bookmark or folder chosen; how many, or 0. */
static size_t
view_menu_bookmark(
	struct library_view *view,
	struct kl_menu_entry *rows)
{
	const struct bookmark *item;
	size_t count;

	/* A row chosen. */
	if (view->list.selected < 0 || (size_t)view->list.selected >= view->shown_count)
		return 0U;

	/* The chosen bookmark. */
	item = view_item(view, view->list.selected);

	/* A bookmark is opened and copied; both are edited. */
	count = 0U;
	if (item->url != NULL) {
		view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Open"), LIBRARY_MENU_OPEN);
		view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Open in New Tab"), LIBRARY_MENU_OPEN_BEHIND);
		view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Copy Link"), LIBRARY_MENU_COPY);
		view_menu_row(rows, count++, KL_MENU_ITEM_SEPARATOR, "", 0U);
	}

	/* Both are edited, moved and deleted. */
	view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Edit..."), LIBRARY_MENU_EDIT);
	view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Move To..."), LIBRARY_MENU_MOVE);
	view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Delete"), LIBRARY_MENU_DELETE);

	/* Succeeded: how many rows. */
	return count;
}

/* The rows of the menu of a folder of the left panel: the root only takes a new folder. */
static size_t
view_menu_folder(
	struct library_view *view,
	struct kl_menu_entry *rows)
{
	size_t count;

	/* A folder is renamed and deleted; the root is not. */
	count = 0U;
	if (view->side_menu != BOOKMARK_ROOT) {
		view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Rename..."), LIBRARY_MENU_FOLDER_RENAME);
		view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Delete"), LIBRARY_MENU_FOLDER_DELETE);
	}

	/* A folder can be made in any. */
	view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("New Folder"), LIBRARY_MENU_FOLDER_NEW);

	/* Succeeded: how many rows. */
	return count;
}

/* Carries out what the menu of a folder of the left panel chose. */
static void
view_menu_side(
	struct library_view *view,
	unsigned item)
{
	if (item == LIBRARY_MENU_FOLDER_NEW) {
		library_sheet_folder(view, view->side_menu);
		return;
	}

	/* The root cannot be renamed or deleted. */
	if (view->side_menu == BOOKMARK_ROOT)
		return;

	/* Renames or deletes the folder. */
	if (item == LIBRARY_MENU_FOLDER_RENAME)
		library_sheet_edit(view, view->side_menu);
	else
		view_remove(view, view->side_menu, -1L);
}

/* Gives the bookmark or folder chosen in the list, or NULL. */
static const struct bookmark *
view_chosen(
	const struct library_view *view)
{
	const struct bookmark *item;

	/* Only the bookmarks' list has a chosen item. */
	if (view->place == LIBRARY_PLACE_HISTORY || view->bookmarks == NULL)
		return NULL;

	/* Nothing is chosen. */
	if (view->list.selected < 0 || (size_t)view->list.selected >= view->shown_count)
		return NULL;

	/* The item of the chosen row. */
	item = view_item(view, view->list.selected);

	/* Succeeded: the item. */
	return item;
}

/*
 * Removes a bookmark or an empty folder at the next frame; a folder with
 * something in it is asked about first.  row is its row in the list (-1 for a
 * folder of the left panel), chosen again after it.
 */
static void
view_remove(
	struct library_view *view,
	uint32_t id,
	long row)
{
	const struct bookmark *item;
	size_t index;
	int holds;

	/* One change at a time, of one still there. */
	if (view->changing || view->bookmarks == NULL)
		return;

	/* Finds the item to delete. */
	item = bookmark_find(view->bookmarks, id);
	if (item == NULL)
		return;

	/* A folder that holds something is asked about. */
	view->removed_row = row;
	holds = 0;
	for (index = 0U; index < view->bookmarks->count && item->url == NULL; index++) {
		if (view->bookmarks->items[index].parent == id) {
			holds = 1;
			break;
		}
	}

	/* A folder holding things asks first. */
	if (holds) {
		library_sheet_delete(view, id);
		return;
	}

	/* The removal, at the next frame. */
	memset(&view->wanted, 0, sizeof(view->wanted));
	view->wanted.kind = BOOKMARK_REMOVE;
	view->wanted.id = id;
	view->opening = LIBRARY_ACT_CHANGE;
	view->redraw = 1;
}

/* Moves the item chosen one step among the items of its folder, shown in their order; returns 1 when the key is used. */
static int
view_step(
	struct library_view *view,
	int down)
{
	const struct bookmark *item;
	long row;
	long before;
	int searching;

	/* Only in the list, and not among words searched, whose order is not the folder's. */
	item = view_chosen(view);
	searching = view_searching(view);
	if (!view->on_list || item == NULL || searching)
		return 0;

	/* The one it goes before: the one above, or the one after the next (none for the last place). */
	row = view->list.selected;
	before = row - 1L;
	if (down)
		before = row + 2L;

	/* A move off either end, or while a change runs, is not made. */
	if (before < 0 || (down && (size_t)(row + 1L) >= view->shown_count) || view->changing)
		return 1;

	/* Builds the move by one place. */
	memset(&view->wanted, 0, sizeof(view->wanted));
	view->wanted.kind = BOOKMARK_MOVE;
	view->wanted.id = item->id;
	view->wanted.parent = item->parent;
	if ((size_t)before < view->shown_count)
		view->wanted.before = view_item(view, before)->id;

	/* The move keeps no removed row. */
	view->removed_row = -1;
	view->opening = LIBRARY_ACT_CHANGE;
	view->redraw = 1;

	/* Succeeded: the key was taken. */
	return 1;
}

/* Gives the change a key or a menu asked to the frame's act, when none waits. */
static void
view_change(
	struct library_view *view,
	struct library_act *act)
{
	if (view->changing)
		return;

	/* Takes the wanted change. */
	act->kind = LIBRARY_ACT_CHANGE;
	act->change = view->wanted;
	view->changing = 1;
	view->message[0] = '\0';
	view->redraw = 1;
}

/* Draws the search field and does what typing in it asks. */
static void
view_search(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *rect,
	uint64_t now_us)
{
	const char *words;
	unsigned changes;
	long first;

	/* The field, which tells what the keys did. */
	words = kl_tr("Search history");
	if (view->place != LIBRARY_PLACE_HISTORY)
		words = kl_tr("Search bookmarks");

	/* Draws the search field and takes what was typed in it. */
	changes = kl_field(ui, style, LIBRARY_ID_SEARCH, rect, &view->search, words);

	/* Esc takes the words out; an empty field has none to take. */
	if ((changes & KL_FIELD_CANCELLED) != 0U && view->search.length > 0U) {
		kl_field_set(&view->search, "");
		view->redraw = 1;
		changes |= KL_FIELD_CHANGED;
	}

	/* Other words give other rows. */
	if ((changes & KL_FIELD_CHANGED) != 0U)
		view_rebuild(view, now_us);

	/* Enter goes on to the pages found. */
	if ((changes & KL_FIELD_SUBMITTED) != 0U) {
		first = view_first_page(view);
		if (first >= 0) {
			view->to_list = 1;
			view->redraw = 1;
		}
	}
}

/* Builds the rows of the words typed, from their top with nothing selected. */
static void
view_rebuild(
	struct library_view *view,
	uint64_t now_us)
{
	int failed;

	/* The bookmarks that have the words. */
	if (view->place != LIBRARY_PLACE_HISTORY) {
		failed = view_shown_build(view);
		if (failed != 0)
			view->bookmarks_error = failed;

		/* The list begins at its top. */
		view->list.selected = -1;
		kl_scroll_move_to(&view->list.scroll, 0.0, 0.0, 0, now_us);
		return;
	}

	/* Without the memory the rows before stay, with the error. */
	failed = library_rows_build(&view->rows, &view->visits, view->search.text);
	if (failed != 0) {
		view->error = failed;
		return;
	}

	/* The new rows are read from the top. */
	view->list.selected = -1;
	kl_scroll_move_to(&view->list.scroll, 0.0, 0.0, 0, now_us);
}

/* Gives the first row that is a page, or -1. */
static long
view_first_page(
	const struct library_view *view)
{
	size_t index;

	/* Every row of the bookmarks can be chosen. */
	if (view->place != LIBRARY_PLACE_HISTORY) {
		if (view->shown_count == 0U)
			return -1;

		/* A folder's first row is its first item. */
		return 0;
	}

	/* Nothing to go to while the history is being read. */
	if (view->loading)
		return -1;

	/* The first row is a heading, the next a page. */
	for (index = 0U; index < view->rows.count; index++) {
		if (!view->rows.rows[index].heading)
			return (long)index;
	}

	/* Failed: no page. */
	return -1;
}

/* Moves the keyboard to the list at its first page, when the last frame's key asked. */
static void
view_to_list(
	struct library_view *view,
	struct kl_ui *ui,
	uint64_t now_us)
{
	long first;

	/* Nothing asked for it. */
	if (!view->to_list)
		return;

	/* Asked once. */
	view->to_list = 0;

	/* The first page, at the top of the list. */
	first = view_first_page(view);
	if (first < 0)
		return;

	/* Chooses the first page and gives the list the keyboard. */
	view->list.selected = first;
	kl_scroll_move_to(&view->list.scroll, 0.0, 0.0, 0, now_us);
	kl_ui_set_focus(ui, LIBRARY_ID_LIST, 0U);
}

/* Draws the rows that show and takes what the person does with them. */
static void
view_list(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *rect,
	int inner,
	struct library_act *act)
{
	const struct library_row *entry;
	const struct bookmark *item;
	struct kl_rect row;
	kl_color ink;
	enum library_act_kind kind;
	unsigned changes;
	unsigned row_changes;
	size_t count;
	size_t first;
	size_t last;
	size_t index;
	long activated;
	int selected;

	/* The keys first, then each row that shows. */
	count = view_count(view);
	changes = kl_list_begin(ui, style, LIBRARY_ID_LIST, rect, &view->list, count, &first, &last);
	activated = -1;
	if ((changes & KL_LIST_ACTIVATED) != 0U)
		activated = view->list.selected;

	/* Draws the rows on screen. */
	for (index = first; index < last; index++) {
		row_changes = kl_list_row(ui, style, LIBRARY_ID_LIST, rect, &view->list, index, &row, &ink);
		if ((row_changes & (KL_LIST_ACTIVATED | KL_LIST_TOUCHED)) != 0U)
			activated = (long)index;

		/* Marks the chosen row. */
		selected = 0;
		if ((long)index == view->list.selected)
			selected = 1;

		/* A bookmark's row. */
		if (view->place != LIBRARY_PLACE_HISTORY) {
			item = view_item(view, (long)index);
			view_row_bookmark(style, item, &row, inner, ink, selected);
			continue;
		}

		/* A heading or a page of the history. */
		entry = &view->rows.rows[index];
		if (entry->heading)
			view_row_heading(view, style, entry, &row, ink, selected);
		else
			view_row_page(view, style, entry, &row, inner, ink, selected);
	}

	/* Ends the list. */
	kl_list_end(ui, style, rect, &view->list);

	/* A page activated is opened, behind with Control held. */
	if (activated < 0)
		return;

	/* Opens it, behind with Control held. */
	kind = LIBRARY_ACT_OPEN;
	if (view->control)
		kind = LIBRARY_ACT_OPEN_BEHIND;

	/* The act is the view's. */
	view_act(view, activated, kind, act);
}

/* Draws a day's heading: its name in bold, and how many pages at the right. */
static void
view_row_heading(
	const struct library_view *view,
	const struct kl_style *style,
	const struct library_row *entry,
	const struct kl_rect *row,
	kl_color ink,
	int selected)
{
	char words[LIBRARY_WORDS_MAX];
	char number[32];
	kl_color faint;
	int baseline;
	int width;

	/* On the selected row every part takes its ink. */
	faint = style->theme->text_faint;
	if (selected)
		faint = ink;

	/* The number first, so that the name stops before it. */
	(void)snprintf(number, sizeof(number), "%zu", entry->count);
	width = kl_text_width(style->text, number, strlen(number), LIBRARY_TEXT_SMALL, 0);
	baseline = kl_text_center(LIBRARY_TEXT_SMALL, row->y, row->height);
	(void)kl_text_draw_fit(style->text, style->canvas, row->x + row->width - LIBRARY_ROW_PAD - width, baseline, number, LIBRARY_TEXT_SMALL, 0, width, faint);

	/* The day's name. */
	view_day_words(words, sizeof(words), entry->from_ms, view->now_ms);
	baseline = kl_text_center(LIBRARY_TEXT_HEADING, row->y, row->height);
	(void)kl_text_draw_fit(style->text, style->canvas, row->x + LIBRARY_ROW_PAD, baseline, words, LIBRARY_TEXT_HEADING, 1, row->width - 3 * LIBRARY_ROW_PAD - width, ink);
}

/* Draws a page: its time, a globe, its title (or URL) and, when there is room, its host. */
static void
view_row_page(
	const struct library_view *view,
	const struct kl_style *style,
	const struct library_row *entry,
	const struct kl_rect *row,
	int inner,
	kl_color ink,
	int selected)
{
	const struct history_visit *visit;
	const char *title;
	char clock[16];
	kl_color second;
	float top;
	int baseline;
	int time_width;
	int x;
	int end;

	/* On the selected row every part takes its ink. */
	visit = &view->visits.visits[entry->visit];
	second = style->theme->text_secondary;
	if (selected)
		second = ink;

	/* The time, in a column as wide as any time. */
	time_width = kl_text_width(style->text, "00:00", 5U, LIBRARY_TEXT_SMALL, 0);
	view_clock_words(clock, sizeof(clock), visit->when_ms);
	baseline = kl_text_center(LIBRARY_TEXT_SMALL, row->y, row->height);
	(void)kl_text_draw_fit(style->text, style->canvas, row->x + LIBRARY_ROW_PAD, baseline, clock, LIBRARY_TEXT_SMALL, 0, time_width, second);

	/* The globe after it. */
	x = row->x + LIBRARY_ROW_PAD + time_width + LIBRARY_ROW_PAD;
	top = (float)row->y + (float)(row->height - LIBRARY_ICON_SIZE) * 0.5f;
	kl_icon_draw(style->canvas, KL_ICON_GLOBE, (float)x, top, (float)LIBRARY_ICON_SIZE, second);
	x += LIBRARY_ICON_SIZE + LIBRARY_ROW_PAD;

	/* The host at the right. */
	end = view_row_host(style, visit->url, inner, row->x + row->width - LIBRARY_ROW_PAD, baseline, second);

	/* The title, or the URL of a page without one, in what is left. */
	title = visit->title;
	if (title[0] == '\0')
		title = visit->url;

	/* Draws the title where there is room. */
	baseline = kl_text_center(LIBRARY_TEXT_TITLE, row->y, row->height);
	if (end > x)
		(void)kl_text_draw_fit(style->text, style->canvas, x, baseline, title, LIBRARY_TEXT_TITLE, 0, end - x, ink);
}

/* Draws a folder or a bookmark: its picture, its title (or URL) and, when there is room, a bookmark's host. */
static void
view_row_bookmark(
	const struct kl_style *style,
	const struct bookmark *item,
	const struct kl_rect *row,
	int inner,
	kl_color ink,
	int selected)
{
	const char *title;
	enum kl_icon icon;
	kl_color second;
	float top;
	int baseline;
	int x;
	int end;

	/* On the selected row every part takes its ink. */
	second = style->theme->text_secondary;
	if (selected)
		second = ink;

	/* A folder's picture, or a page's globe. */
	icon = KL_ICON_GLOBE;
	if (item->url == NULL)
		icon = KL_ICON_FOLDER_LINE;

	/* Draws the icon. */
	x = row->x + LIBRARY_ROW_PAD;
	top = (float)row->y + (float)(row->height - LIBRARY_ICON_SIZE) * 0.5f;
	kl_icon_draw(style->canvas, icon, (float)x, top, (float)LIBRARY_ICON_SIZE, second);
	x += LIBRARY_ICON_SIZE + LIBRARY_ROW_PAD;

	/* A bookmark's host at the right. */
	end = row->x + row->width - LIBRARY_ROW_PAD;
	baseline = kl_text_center(LIBRARY_TEXT_SMALL, row->y, row->height);
	if (item->url != NULL)
		end = view_row_host(style, item->url, inner, end, baseline, second);

	/* The title, or the URL of a page without one, in what is left. */
	title = item->title;
	if (title[0] == '\0' && item->url != NULL)
		title = item->url;

	/* Draws the title where there is room. */
	baseline = kl_text_center(LIBRARY_TEXT_TITLE, row->y, row->height);
	if (end > x)
		(void)kl_text_draw_fit(style->text, style->canvas, x, baseline, title, LIBRARY_TEXT_TITLE, 0, end - x, ink);
}

/* Draws a URL's host at the right end of a row, in a wide enough panel and taking no more than its share; gives the new end. */
static int
view_row_host(
	const struct kl_style *style,
	const char *url,
	int inner,
	int end,
	int baseline,
	kl_color color)
{
	const char *host;
	char name[LIBRARY_HOST_MAX];
	size_t length;
	int width;
	int most;

	/* A narrow panel and a URL without a host show none. */
	length = history_host(url, &host);
	if (inner < LIBRARY_HOST_ROOM || length == 0U)
		return end;

	/* Keeps the host to the room of the name. */
	if (length >= sizeof(name))
		length = sizeof(name) - 1U;

	/* Copies the host. */
	memcpy(name, host, length);
	name[length] = '\0';

	/* At the right, cut to its share. */
	most = inner * LIBRARY_HOST_SHARE / 100;
	width = kl_text_width(style->text, name, length, LIBRARY_TEXT_SMALL, 0);
	if (width > most)
		width = most;

	/* Draws the host at the row's end. */
	(void)kl_text_draw_fit(style->text, style->canvas, end - width, baseline, name, LIBRARY_TEXT_SMALL, 0, width, color);

	/* Succeeded: what is left of the row ends before it. */
	return end - width - LIBRARY_ROW_PAD;
}

/* Gives the word that stands in place of the list, or NULL for the rows. */
static const char *
view_status(
	const struct library_view *view)
{
	int searching;

	/* The bookmarks: not read yet, none to show, or why. */
	if (view->place != LIBRARY_PLACE_HISTORY) {
		if (view->shown_count > 0U)
			return NULL;

		/* The bookmarks could not be read. */
		if (view->bookmarks_error != 0)
			return kl_tr("Bookmarks cannot be read.");

		/* They are not read yet. */
		if (view->bookmarks == NULL)
			return kl_tr("Loading...");

		/* A search that finds nothing. */
		searching = view_searching(view);
		if (searching)
			return kl_tr("Nothing found");

		/* An empty folder. */
		return kl_tr("No bookmarks here");
	}

	/* Still being read. */
	if (view->loading)
		return kl_tr("Loading...");

	/* Rows show whatever else happened. */
	if (view->rows.count > 0U)
		return NULL;

	/* Why there are none. */
	if (view->error != 0)
		return kl_tr("History cannot be read.");

	/* No page visited yet. */
	if (view->visits.count == 0U)
		return kl_tr("No pages yet");

	/* A search that finds nothing. */
	return kl_tr("Nothing found");
}

/* Draws a word in the middle of the list's place. */
static void
view_message(
	const struct kl_style *style,
	const struct kl_rect *area,
	const char *message)
{
	int width;
	int x;
	int baseline;

	/* Centred, and cut when the panel is narrower than the word. */
	width = kl_text_width(style->text, message, strlen(message), LIBRARY_TEXT_TITLE, 0);
	if (width > area->width)
		width = area->width;

	/* Draws it in the middle of the area. */
	x = area->x + (area->width - width) / 2;
	baseline = kl_text_center(LIBRARY_TEXT_TITLE, area->y, area->height);
	(void)kl_text_draw_fit(style->text, style->canvas, x, baseline, message, LIBRARY_TEXT_TITLE, 0, width, style->theme->text_secondary);
}

/* Names the day that begins at day_ms: today, yesterday, a month and day of this year, or with the year. */
static void
view_day_words(
	char *out,
	size_t size,
	int64_t day_ms,
	int64_t now_ms)
{
	const struct tm *local;
	const char *month;
	struct tm day;
	int64_t today;
	int64_t yesterday;
	int64_t unused;
	time_t seconds;
	char date[16];
	char year[16];
	int this_year;
	int failed;

	/* Today and the day before have their own names. */
	library_day(now_ms, &today, &unused);
	if (day_ms == today) {
		(void)snprintf(out, size, "%s", kl_tr("Today"));
		return;
	}

	/* The day before is yesterday. */
	library_day(today - 1, &yesterday, &unused);
	if (day_ms == yesterday) {
		(void)snprintf(out, size, "%s", kl_tr("Yesterday"));
		return;
	}

	/* The year of now, to tell whether this day is in it. */
	out[0] = '\0';
	seconds = (time_t)(now_ms / 1000);
	local = localtime(&seconds);
	if (local == NULL)
		return;

	/* Keeps this year, to leave it off a day of this year. */
	this_year = local->tm_year;
	seconds = (time_t)(day_ms / 1000);
	local = localtime(&seconds);
	if (local == NULL)
		return;

	/* The month's name and the day. */
	day = *local;
	month = kl_trc("month", view_months[day.tm_mon]);
	(void)snprintf(date, sizeof(date), "%d", day.tm_mday);
	(void)snprintf(year, sizeof(year), "%d", day.tm_year + 1900);

	/* The month and day, with the year when it is not this one; in English where the pattern cannot be filled. */
	if (day.tm_year == this_year) {
		failed = kl_tr_format(out, size, kl_trc("date", "{1} {2}"), month, date, (const char *)NULL);
		if (failed != 0)
			(void)snprintf(out, size, "%s %s", month, date);

		/* The year is this one. */
		return;
	}

	/* A day of another year names it. */
	failed = kl_tr_format(out, size, kl_trc("date", "{1} {2}, {3}"), month, date, year, (const char *)NULL);
	if (failed != 0)
		(void)snprintf(out, size, "%s %s, %s", month, date, year);
}

/* Writes the local time of a moment as hours and minutes. */
static void
view_clock_words(
	char *out,
	size_t size,
	int64_t when_ms)
{
	const struct tm *local;
	time_t seconds;

	/* A moment the C library cannot tell gives nothing. */
	out[0] = '\0';
	seconds = (time_t)(when_ms / 1000);
	local = localtime(&seconds);
	if (local == NULL)
		return;

	/* The time of day. */
	(void)snprintf(out, size, "%02d:%02d", local->tm_hour, local->tm_min);
}

/* Says what is to be done with a row: a removal takes a heading too, the rest only a page. */
static void
view_act(
	struct library_view *view,
	long index,
	enum library_act_kind kind,
	struct library_act *act)
{
	const struct library_row *entry;
	const struct bookmark *item;
	size_t count;

	/* A row there is. */
	count = view_count(view);
	if (index < 0 || (size_t)index >= count)
		return;

	/* A folder opens into the list; a bookmark opens or gives its URL. */
	if (view->place != LIBRARY_PLACE_HISTORY) {
		item = view_item(view, index);
		if (item->url == NULL) {
			if (kind == LIBRARY_ACT_OPEN || kind == LIBRARY_ACT_OPEN_BEHIND)
				library_view_go(view, (int)item->id);

			/* A folder is only opened. */
			return;
		}

		/* A bookmark is opened or copied; it is removed elsewhere. */
		if (kind != LIBRARY_ACT_ERASE) {
			act->kind = kind;
			act->url = item->url;
		}

		/* The bookmark's act is done. */
		return;
	}

	/* A row of the history is removed. */
	if (kind == LIBRARY_ACT_ERASE) {
		view_erase(view, index, act);
		return;
	}

	/* Only a page opens or gives its URL. */
	entry = &view->rows.rows[index];
	if (entry->heading)
		return;

	/* The page's act. */
	act->kind = kind;
	act->url = view->visits.visits[entry->visit].url;
}

/* Asks to remove a row's visits: a page's on its day, or all of a heading's day. */
static void
view_erase(
	struct library_view *view,
	long index,
	struct library_act *act)
{
	const struct library_row *entry;

	/* One removal at a time. */
	if (view->busy)
		return;

	/* The row removed. */
	entry = &view->rows.rows[index];
	act->kind = LIBRARY_ACT_ERASE;
	act->erase.from_ms = entry->from_ms;
	act->erase.to_ms = entry->to_ms;
	act->erase.url = NULL;
	act->erase.host = NULL;
	if (!entry->heading)
		act->erase.url = view->visits.visits[entry->visit].url;

	/* The view waits for the removal. */
	library_view_erasing(view, index);
}

/* Asks to remove every visit of the chosen page's host. */
static void
view_erase_site(
	struct library_view *view,
	struct library_act *act)
{
	const char *host;
	size_t length;

	/* One removal at a time, of a host there is. */
	if (view->busy)
		return;

	/* The host of the chosen row. */
	length = library_view_site(view, &host);
	if (length == 0U || length >= sizeof(view->erase_host))
		return;

	/* Keeps the host until the erasing is done. */
	memcpy(view->erase_host, host, length);
	view->erase_host[length] = '\0';

	/* Asks to erase every visit of the host. */
	act->kind = LIBRARY_ACT_ERASE;
	act->erase.from_ms = INT64_MIN;
	act->erase.to_ms = INT64_MAX;
	act->erase.url = NULL;
	act->erase.host = view->erase_host;
	library_view_erasing(view, view->list.selected);
}

/* Chooses, after a removal, the row at the removed one's place: the page under a heading there, else the one above. */
static void
view_select_after(
	struct library_view *view)
{
	long selected;
	long count;

	/* The removal is done. */
	view->reading_after = 0;
	view->busy = 0;

	/* The place, within what is left. */
	count = (long)view->rows.count;
	selected = view->erased_row;
	view->erased_row = -1;
	if (selected >= count)
		selected = count - 1L;

	/* A heading there gives way to the row below it, or above at the end. */
	if (selected >= 0 && view->rows.rows[selected].heading) {
		if (selected + 1L < count)
			selected++;
		else
			selected--;
	}

	/* The chosen row. */
	view->list.selected = selected;
}

/* Chooses the row under the point a menu was asked at, and asks for the menu there. */
static void
view_context_take(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	struct library_act *act)
{
	struct kl_rect side;
	struct kl_rect panel;
	long row;
	int gap;
	int found;

	/* Nothing asked. */
	if (!view->menu_wanted)
		return;

	/* Asked once. */
	view->menu_wanted = 0;
	if (view->sheet != LIBRARY_SHEET_NONE)
		return;

	/* A folder of the left panel has its own menu. */
	gap = 0;
	if (style->glass)
		gap = LIBRARY_GLASS_GAP;

	/* The two columns. */
	view_columns(view, width, height, gap, &side, &panel);
	view->menu_side = 0;
	view->menu_more = 0;
	if (side.width > 0 && view->menu_x < side.x + side.width) {
		found = library_side_row_at(view, style, &side, view->menu_x, view->menu_y, &view->side_menu);
		if (!found)
			return;

		/* A menu of the folder under the point. */
		view->menu_side = 1;
		act->kind = LIBRARY_ACT_MENU;
		act->x = view->menu_x;
		act->y = view->menu_y;
		return;
	}

	/* A menu only on a row, which is chosen with the keyboard. */
	row = library_view_row_at(view, style, width, height, view->menu_x, view->menu_y);
	if (row < 0)
		return;

	/* The menu is the row's. */
	view->list.selected = row;
	kl_ui_set_focus(ui, LIBRARY_ID_LIST, 0U);
	act->kind = LIBRARY_ACT_MENU;
	act->x = view->menu_x;
	act->y = view->menu_y;
}

/* Fills one row of the menu, numbered by its place. */
static void
view_menu_row(
	struct kl_menu_entry *rows,
	size_t index,
	unsigned type,
	const char *label,
	unsigned action)
{
	memset(&rows[index], 0, sizeof(rows[index]));
	rows[index].id = (uint32_t)index + 1U;
	rows[index].parent = KL_MENU_ROOT;
	rows[index].type = type;
	rows[index].label = label;
	rows[index].action = action;
	rows[index].role = KL_MENU_ROLE_NONE;
}
