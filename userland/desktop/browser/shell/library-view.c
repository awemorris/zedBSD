/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window of the browser's history: one panel with a search field and the
 * pages visited, newest first, under a heading for each day.  Each page shows
 * the time, the title and, when there is room, the host.
 *
 * The rows are built again when the words searched change or new visits are
 * taken; a frame draws only the rows that show.  Enter or the down arrow in
 * the search move the keyboard to the first page; Enter, a double click or a
 * finger's tap on a page open it.  Delete removes the chosen row's visits (a
 * page's on its day, or a heading's whole day), and the right button or a
 * long press on a row opens its menu, which also removes a whole site.  The
 * list changes only when the history is read again after a removal.
 *
 * "Clear History..." beside the search puts a card in place of the search and
 * the list, which asks how far back to clear (the last hour at first); what
 * is not drawn takes no input, so that the rows wait behind it unused.
 */

#include "shell/library-view.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

/* The panel: its distance from the window's edges, its corner, and the room inside it. */
#define LIBRARY_MARGIN		8
#define LIBRARY_PANEL_RADIUS	16
#define LIBRARY_PADDING		12

/* The space between the search and the list, and the room the list keeps beside its rows for the scroll bar. */
#define LIBRARY_GAP		8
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

/* The card: the sizes of its title and words, their lines' height, the items' width and the room between its parts. */
#define LIBRARY_TEXT_CARD	16U
#define LIBRARY_TEXT_BODY	13U
#define LIBRARY_LINE		20
#define LIBRARY_CARD_ITEMS	320
#define LIBRARY_CARD_GAP	12
#define LIBRARY_BODY_LINES	6
#define LIBRARY_BODY_MAX	512U

/* The key F, which goes to the search with Control. */
#define LIBRARY_KEY_F		33U

/* The widgets' numbers. */
#define LIBRARY_ID_SEARCH	1U
#define LIBRARY_ID_LIST		2U
#define LIBRARY_ID_CLEAR_OPEN	3U
#define LIBRARY_ID_SPAN		4U
#define LIBRARY_ID_CLEAR	5U
#define LIBRARY_ID_CANCEL	6U

static void view_rects(const struct library_view *view, const struct kl_style *style, int width, int height, struct kl_rect *panel, struct kl_rect *search, struct kl_rect *button, struct kl_rect *list);
static void view_clear_button(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *rect);
static void view_ask(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *panel, struct library_act *act);
static int view_body(const struct kl_style *style, const char *body, int x, int y, int width);
static void view_ask_end(struct library_view *view);
static void view_clear(struct library_view *view, struct library_act *act);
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
static void view_erasing(struct library_view *view, long index);
static void view_select_after(struct library_view *view);
static void view_context_take(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, struct library_act *act);
static void view_menu_row(struct kl_menu_entry *rows, size_t index, unsigned type, const char *label, unsigned action);

/* The English names of the months, translated with the context "month". */
static const char *const view_months[12] = {
	"Jan", "Feb", "Mar", "Apr", "May", "Jun",
	"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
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

	/* The person starts by typing what to look for. */
	view->focus_wanted = LIBRARY_ID_SEARCH;
	view->erased_row = -1;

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
	/* The list's scroll, the rows and the visits. */
	kl_list_release(&view->list);
	library_rows_release(&view->rows);
	history_release(&view->visits);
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
	int64_t from;
	size_t index;
	long selected;
	int heading;
	int found;
	int failed;
	int same;

	/* The page selected now, by its day and URL, which the new visits may keep. */
	url = NULL;
	from = 0;
	heading = 0;
	found = 0;
	if (view->list.selected >= 0 && (size_t)view->list.selected < view->rows.count) {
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
	view->redraw = 1;
	view->now_ms = now_ms;
	failed = library_rows_build(&view->rows, visits, view->search.text);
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
		if (!heading) {
			same = strcmp(visits->visits[row->visit].url, url);
			if (same != 0)
				continue;
		}
		selected = (long)index;
		found = 0;
	}

	/* The view keeps the visits in place of the old ones. */
	history_release(&view->visits);
	view->visits = *visits;
	memset(visits, 0, sizeof(*visits));
	view->error = error;
	view->list.selected = selected;

	/* After a removal the row at the same place is chosen instead. */
	if (view->reading_after)
		view_select_after(view);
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
	struct kl_rect all;
	struct kl_rect panel;
	struct kl_rect search;
	struct kl_rect button;
	struct kl_rect list;
	struct kl_rect area;
	const char *status;

	/* Nothing is chosen until a row says so. */
	memset(act, 0, sizeof(*act));
	view->redraw = 0;

	/* The keyboard goes where the last change asked. */
	if (view->focus_wanted != 0U)
		kl_ui_set_focus(ui, view->focus_wanted, 0U);
	view->focus_wanted = 0U;
	view_to_list(view, ui, now_us);

	/* What a key asked for is the selected row's, when there is one still. */
	if (view->opening != LIBRARY_ACT_NONE)
		view_act(view, view->list.selected, view->opening, act);
	view->opening = LIBRARY_ACT_NONE;

	/* A menu asked for is the row's under its point. */
	view_context_take(view, ui, style, width, height, act);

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

	/* The panel; the card stands in it alone. */
	view_rects(view, style, width, height, &panel, &search, &button, &list);
	kl_panel(style, &panel, 0);
	if (view->asking) {
		view_ask(view, ui, style, &panel, act);
	} else {
		/* The search at its top, and the button that asks what to clear. */
		view_search(view, ui, style, &search, now_us);
		view_clear_button(view, ui, style, &button);

		/* Why the last removal failed, in a line under the search. */
		if (view->message[0] != '\0') {
			area = search;
			area.y += search.height + LIBRARY_GAP;
			area.height = style->theme->row_height;
			(void)kl_text_draw_fit(style->text, style->canvas, area.x + LIBRARY_ROW_PAD, kl_text_center(LIBRARY_TEXT_TITLE, area.y, area.height),
			    view->message, LIBRARY_TEXT_TITLE, 0, list.width - LIBRARY_ROW_BAR - 2 * LIBRARY_ROW_PAD, style->theme->danger);
		}

		/* A word in place of the list, or the rows. */
		status = view_status(view);
		if (status != NULL) {
			area = list;
			area.width -= LIBRARY_ROW_BAR;
			view_message(style, &area, status);
		} else {
			view_list(view, ui, style, &list, panel.width - 2 * LIBRARY_PADDING, act);
		}
	}

	/* The frame's end, whether something still moves, and where the keyboard is now. */
	view->typing = kl_ui_has_focus(ui, LIBRARY_ID_SEARCH, 0U);
	view->on_clear = kl_ui_has_focus(ui, LIBRARY_ID_CLEAR_OPEN, 0U);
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
	long first;

	/* The card takes Esc to clear nothing, and nothing else goes to the rows behind it. */
	if (view->asking) {
		if (event->kind != KL_EVENT_KEY || event->code != KL_KEY_ESC || event->modifiers != 0U)
			return 0;
		view_ask_end(view);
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

	/* Delete removes the row chosen in the list; the search's own Delete the field takes. */
	if (event->code == KL_KEY_DELETE && event->modifiers == 0U) {
		if (view->typing || view->on_clear || view->list.selected < 0)
			return 0;
		view->opening = LIBRARY_ACT_ERASE;
		view->redraw = 1;
		return 1;
	}

	/* The down arrow reaches the pages from the search. */
	if (event->code == KL_KEY_DOWN && event->modifiers == 0U) {
		first = view_first_page(view);
		if (first < 0)
			return 0;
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
	if ((event->modifiers & KL_MOD_CTRL) == 0U)
		return 0;
	if (view->typing || view->list.selected < 0)
		return 0;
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
	struct kl_rect panel;
	struct kl_rect search;
	struct kl_rect button;
	struct kl_rect list;
	const char *status;
	long index;

	/* No rows while a word or the card stands in their place. */
	status = view_status(view);
	if (status != NULL || view->asking)
		return -1;

	/* The point has to be inside the list, beside its scroll bar's room. */
	view_rects(view, style, width, height, &panel, &search, &button, &list);
	if (x < list.x || x >= list.x + list.width - LIBRARY_ROW_BAR)
		return -1;
	if (y < list.y || y >= list.y + list.height)
		return -1;

	/* The row the scroll has under it. */
	index = (long)(y - list.y + (int)view->list.scroll.y) / (long)style->theme->row_height;
	if ((size_t)index >= view->rows.count)
		return -1;

	/* Succeeded: the row under the point. */
	return index;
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
 * The person does something new: the last failure's word goes.
 */
void
library_view_quiet(
	struct library_view *view)
{
	/* Nothing said. */
	if (view->message[0] == '\0')
		return;
	view->message[0] = '\0';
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
	if (view->list.selected < 0 || (size_t)view->list.selected >= view->rows.count)
		return 0U;
	entry = &view->rows.rows[view->list.selected];

	/* A day is removed; a page is opened, copied and removed. */
	count = 0U;
	if (!entry->heading) {
		view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Open"), LIBRARY_MENU_OPEN);
		view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Open in New Tab"), LIBRARY_MENU_OPEN_BEHIND);
		view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Copy Link"), LIBRARY_MENU_COPY);
		view_menu_row(rows, count++, KL_MENU_ITEM_SEPARATOR, "", 0U);
	}
	view_menu_row(rows, count++, KL_MENU_ITEM_NORMAL, kl_tr("Remove"), LIBRARY_MENU_REMOVE);

	/* A page of a host also offers to remove all of the host. */
	length = library_view_site(view, &host);
	if (length == 0U)
		return count;
	if (length >= sizeof(name))
		length = sizeof(name) - 1U;
	memcpy(name, host, length);
	name[length] = '\0';
	failed = kl_tr_format(view->menu_label, sizeof(view->menu_label), kl_tr("Remove All from {1}"), name, (const char *)NULL);
	if (failed != 0)
		(void)snprintf(view->menu_label, sizeof(view->menu_label), "Remove All from %s", name);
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
	/* Nothing until the item says so, and nothing behind the card. */
	memset(act, 0, sizeof(*act));
	view->redraw = 1;
	if (view->asking)
		return;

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

	/* Only a page has one. */
	if (view->list.selected < 0 || (size_t)view->list.selected >= view->rows.count)
		return 0U;
	entry = &view->rows.rows[view->list.selected];
	if (entry->heading)
		return 0U;

	/* Succeeded: the host of its URL (0 for a file). */
	length = history_host(view->visits.visits[entry->visit].url, host);
	return length;
}

/*
 * Lists the window's glass panel for a window of width by height units.
 */
size_t
library_view_panels(
	int width,
	int height,
	struct kl_glass_panel *panels,
	size_t capacity)
{
	/* Without room there is nothing to list. */
	if (capacity == 0U)
		return 0U;

	/* The one panel, as a frame draws it. */
	memset(&panels[0], 0, sizeof(panels[0]));
	panels[0].x = LIBRARY_MARGIN;
	panels[0].y = LIBRARY_MARGIN;
	panels[0].width = width - 2 * LIBRARY_MARGIN;
	panels[0].height = height - 2 * LIBRARY_MARGIN;
	panels[0].radius = LIBRARY_PANEL_RADIUS;
	panels[0].kind = KL_GLASS_CARD;

	/* Succeeded: the panel listed. */
	return 1U;
}

/* Places the panel, the search and "Clear History..." at its top and the list below them, under the line of a failure. */
static void
view_rects(
	const struct library_view *view,
	const struct kl_style *style,
	int width,
	int height,
	struct kl_rect *panel,
	struct kl_rect *search,
	struct kl_rect *button,
	struct kl_rect *list)
{
	int inner;

	/* The panel, the window less its edges. */
	panel->x = LIBRARY_MARGIN;
	panel->y = LIBRARY_MARGIN;
	panel->width = width - 2 * LIBRARY_MARGIN;
	panel->height = height - 2 * LIBRARY_MARGIN;
	inner = panel->width - 2 * LIBRARY_PADDING;

	/* The button at the right of the top, and the search in what is left. */
	button->width = kl_button_width(style, kl_tr("Clear History..."));
	button->x = panel->x + panel->width - LIBRARY_PADDING - button->width;
	button->y = panel->y + LIBRARY_PADDING;
	button->height = style->theme->control_height;
	search->x = panel->x + LIBRARY_PADDING;
	search->y = button->y;
	search->width = inner - button->width - LIBRARY_GAP;
	search->height = style->theme->control_height;

	/* The list takes the rest; its scroll bar stands in the padding. */
	list->x = search->x;
	list->y = search->y + search->height + LIBRARY_GAP;
	if (view->message[0] != '\0')
		list->y += style->theme->row_height;
	list->width = inner + LIBRARY_ROW_BAR;
	list->height = panel->y + panel->height - LIBRARY_PADDING - list->y;
	if (list->height < 0)
		list->height = 0;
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
	pressed = kl_button(ui, style, LIBRARY_ID_CLEAR_OPEN, rect, kl_tr("Clear History..."), flags);
	if (!pressed)
		return;

	/* The card, the last hour chosen and the keyboard on Cancel. */
	view->asking = 1;
	view->span = LIBRARY_SPAN_HOUR;
	view->message[0] = '\0';
	view->opening = LIBRARY_ACT_NONE;
	view->menu_wanted = 0;
	view->focus_wanted = LIBRARY_ID_CANCEL;
	view->redraw = 1;
}

/* Draws the card that asks how far back to clear, in the panel. */
static void
view_ask(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *panel,
	struct library_act *act)
{
	static const enum kl_icon icons[LIBRARY_SPANS] = { KL_ICON_RECENTS, KL_ICON_TODAY, KL_ICON_LIST, KL_ICON_TRASH };
	const char *labels[LIBRARY_SPANS];
	struct kl_rect item;
	struct kl_rect button;
	int inner;
	int index;
	int current;
	int pressed;
	int x;
	int y;

	/* The title. */
	x = panel->x + LIBRARY_PADDING;
	y = panel->y + LIBRARY_PADDING;
	inner = panel->width - 2 * LIBRARY_PADDING;
	(void)kl_text_draw_fit(style->text, style->canvas, x, kl_text_center(LIBRARY_TEXT_CARD, y, style->theme->control_height),
	    kl_tr("Clear history?"), LIBRARY_TEXT_CARD, 1, inner, style->theme->text);
	y += style->theme->control_height;

	/* What goes and what stays. */
	y = view_body(style, kl_tr("The pages you visited are removed from this computer. Bookmarks, cookies and signed-in sites stay."), x, y, inner);
	y += LIBRARY_GAP;

	/* How far back. */
	labels[LIBRARY_SPAN_HOUR] = kl_tr("Last hour");
	labels[LIBRARY_SPAN_TODAY] = kl_tr("Today");
	labels[LIBRARY_SPAN_WEEK] = kl_tr("Last 7 days");
	labels[LIBRARY_SPAN_ALL] = kl_tr("All time");
	item.x = x;
	item.width = inner;
	if (item.width > LIBRARY_CARD_ITEMS)
		item.width = LIBRARY_CARD_ITEMS;
	item.height = style->theme->row_height;
	for (index = 0; index < LIBRARY_SPANS; index++) {
		item.y = y;
		current = 0;
		if (index == view->span)
			current = 1;
		pressed = kl_sidebar_item(ui, style, LIBRARY_ID_SPAN, (uint32_t)index, &item, icons[index], labels[index], current);
		if (pressed) {
			view->span = index;
			view->redraw = 1;
		}
		y += item.height;
	}

	/* Clear, and Cancel beside it. */
	button.x = x;
	button.y = y + LIBRARY_CARD_GAP;
	button.width = kl_button_width(style, kl_tr("Clear"));
	button.height = style->theme->control_height;
	pressed = kl_button(ui, style, LIBRARY_ID_CLEAR, &button, kl_tr("Clear"), KL_BUTTON_DANGER);
	if (pressed)
		view_clear(view, act);
	button.x += button.width + LIBRARY_GAP;
	button.width = kl_button_width(style, kl_tr("Cancel"));
	pressed = kl_button(ui, style, LIBRARY_ID_CANCEL, &button, kl_tr("Cancel"), 0U);
	if (pressed && view->asking)
		view_ask_end(view);
}

/* Writes the card's words broken into lines, and gives the height they end at. */
static int
view_body(
	const struct kl_style *style,
	const char *body,
	int x,
	int y,
	int width)
{
	char line[LIBRARY_BODY_MAX];
	size_t length;
	int lines;

	/* Each line holds what fits; the spaces that ended it are passed over. */
	for (lines = 0; lines < LIBRARY_BODY_LINES && body[0] != '\0'; lines++) {
		length = kl_text_break(style->text, body, LIBRARY_TEXT_BODY, 0, width);
		if (length == 0U)
			break;
		if (length >= sizeof(line))
			length = sizeof(line) - 1U;
		memcpy(line, body, length);
		line[length] = '\0';
		(void)kl_text_draw_fit(style->text, style->canvas, x, kl_text_center(LIBRARY_TEXT_BODY, y, LIBRARY_LINE), line, LIBRARY_TEXT_BODY, 0, width, style->theme->text_secondary);
		y += LIBRARY_LINE;
		body += length;
		while (body[0] == ' ')
			body++;
	}

	/* Succeeded: where the words end. */
	return y;
}

/* Takes the card away, the keyboard going back to the button that opened it. */
static void
view_ask_end(
	struct library_view *view)
{
	view->asking = 0;
	view->focus_wanted = LIBRARY_ID_CLEAR_OPEN;
	view->redraw = 1;
}

/* Asks to remove every visit of the time the card chose, up to any later one (a clock that went back). */
static void
view_clear(
	struct library_view *view,
	struct library_act *act)
{
	int64_t today;
	int64_t unused;
	int64_t from;

	/* One removal at a time. */
	view_ask_end(view);
	if (view->busy)
		return;

	/* Where the time begins. */
	from = INT64_MIN;
	if (view->span == LIBRARY_SPAN_HOUR)
		from = view->now_ms - 60LL * 60LL * 1000LL;
	if (view->span == LIBRARY_SPAN_TODAY) {
		library_day(view->now_ms, &today, &unused);
		from = today;
	}
	if (view->span == LIBRARY_SPAN_WEEK)
		from = view->now_ms - 7LL * 24LL * 60LL * 60LL * 1000LL;

	act->kind = LIBRARY_ACT_ERASE;
	act->erase.from_ms = from;
	act->erase.to_ms = INT64_MAX;
	act->erase.url = NULL;
	act->erase.host = NULL;
	view_erasing(view, view->list.selected);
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
	unsigned changes;
	long first;

	/* The field, which tells what the keys did. */
	changes = kl_field(ui, style, LIBRARY_ID_SEARCH, rect, &view->search, kl_tr("Search history"));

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
	view->to_list = 0;

	/* The first page, at the top of the list. */
	first = view_first_page(view);
	if (first < 0)
		return;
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
	struct kl_rect row;
	kl_color ink;
	enum library_act_kind kind;
	unsigned changes;
	unsigned row_changes;
	size_t first;
	size_t last;
	size_t index;
	long activated;
	int selected;

	/* The keys first, then each row that shows. */
	changes = kl_list_begin(ui, style, LIBRARY_ID_LIST, rect, &view->list, view->rows.count, &first, &last);
	activated = -1;
	if ((changes & KL_LIST_ACTIVATED) != 0U)
		activated = view->list.selected;
	for (index = first; index < last; index++) {
		row_changes = kl_list_row(ui, style, LIBRARY_ID_LIST, rect, &view->list, index, &row, &ink);
		if ((row_changes & (KL_LIST_ACTIVATED | KL_LIST_TOUCHED)) != 0U)
			activated = (long)index;
		selected = 0;
		if ((long)index == view->list.selected)
			selected = 1;
		entry = &view->rows.rows[index];
		if (entry->heading)
			view_row_heading(view, style, entry, &row, ink, selected);
		else
			view_row_page(view, style, entry, &row, inner, ink, selected);
	}
	kl_list_end(ui, style, rect, &view->list);

	/* A page activated is opened, behind with Control held. */
	if (activated < 0)
		return;
	kind = LIBRARY_ACT_OPEN;
	if (view->control)
		kind = LIBRARY_ACT_OPEN_BEHIND;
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
	const char *host;
	char clock[16];
	char name[LIBRARY_HOST_MAX];
	kl_color second;
	size_t length;
	float top;
	int baseline;
	int time_width;
	int host_width;
	int most;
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

	/* The host at the right, in a wide enough panel, taking no more than its share. */
	end = row->x + row->width - LIBRARY_ROW_PAD;
	length = history_host(visit->url, &host);
	if (inner >= LIBRARY_HOST_ROOM && length > 0U) {
		if (length >= sizeof(name))
			length = sizeof(name) - 1U;
		memcpy(name, host, length);
		name[length] = '\0';
		most = inner * LIBRARY_HOST_SHARE / 100;
		host_width = kl_text_width(style->text, name, length, LIBRARY_TEXT_SMALL, 0);
		if (host_width > most)
			host_width = most;
		(void)kl_text_draw_fit(style->text, style->canvas, end - host_width, baseline, name, LIBRARY_TEXT_SMALL, 0, host_width, second);
		end -= host_width + LIBRARY_ROW_PAD;
	}

	/* The title, or the URL of a page without one, in what is left. */
	title = visit->title;
	if (title[0] == '\0')
		title = visit->url;
	baseline = kl_text_center(LIBRARY_TEXT_TITLE, row->y, row->height);
	if (end > x)
		(void)kl_text_draw_fit(style->text, style->canvas, x, baseline, title, LIBRARY_TEXT_TITLE, 0, end - x, ink);
}

/* Gives the word that stands in place of the list, or NULL for the rows. */
static const char *
view_status(
	const struct library_view *view)
{
	/* Still being read. */
	if (view->loading)
		return kl_tr("Loading...");

	/* Rows show whatever else happened. */
	if (view->rows.count > 0U)
		return NULL;

	/* Why there are none. */
	if (view->error != 0)
		return kl_tr("History cannot be read.");
	if (view->visits.count == 0U)
		return kl_tr("No pages yet");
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
	this_year = local->tm_year;
	seconds = (time_t)(day_ms / 1000);
	local = localtime(&seconds);
	if (local == NULL)
		return;
	day = *local;
	month = kl_trc("month", view_months[day.tm_mon]);
	(void)snprintf(date, sizeof(date), "%d", day.tm_mday);
	(void)snprintf(year, sizeof(year), "%d", day.tm_year + 1900);

	/* The month and day, with the year when it is not this one; in English where the pattern cannot be filled. */
	if (day.tm_year == this_year) {
		failed = kl_tr_format(out, size, kl_trc("date", "{1} {2}"), month, date, (const char *)NULL);
		if (failed != 0)
			(void)snprintf(out, size, "%s %s", month, date);
		return;
	}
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

	/* A row there is. */
	if (index < 0 || (size_t)index >= view->rows.count)
		return;
	if (kind == LIBRARY_ACT_ERASE) {
		view_erase(view, index, act);
		return;
	}

	/* Only a page opens or gives its URL. */
	entry = &view->rows.rows[index];
	if (entry->heading)
		return;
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
	entry = &view->rows.rows[index];
	act->kind = LIBRARY_ACT_ERASE;
	act->erase.from_ms = entry->from_ms;
	act->erase.to_ms = entry->to_ms;
	act->erase.url = NULL;
	act->erase.host = NULL;
	if (!entry->heading)
		act->erase.url = view->visits.visits[entry->visit].url;
	view_erasing(view, index);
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
	length = library_view_site(view, &host);
	if (length == 0U || length >= sizeof(view->erase_host))
		return;
	memcpy(view->erase_host, host, length);
	view->erase_host[length] = '\0';

	act->kind = LIBRARY_ACT_ERASE;
	act->erase.from_ms = INT64_MIN;
	act->erase.to_ms = INT64_MAX;
	act->erase.url = NULL;
	act->erase.host = view->erase_host;
	view_erasing(view, view->list.selected);
}

/* A removal starts: its row is kept for after, and no other starts until it is read. */
static void
view_erasing(
	struct library_view *view,
	long index)
{
	view->busy = 1;
	view->erased_row = index;
	view->reading_after = 0;
	view->message[0] = '\0';
}

/* Chooses, after a removal, the row at the removed one's place: the page under a heading there, else the one above. */
static void
view_select_after(
	struct library_view *view)
{
	long selected;
	long count;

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
	long row;

	/* Nothing asked. */
	if (!view->menu_wanted)
		return;
	view->menu_wanted = 0;
	if (view->asking)
		return;

	/* A menu only on a row, which is chosen with the keyboard. */
	row = library_view_row_at(view, style, width, height, view->menu_x, view->menu_y);
	if (row < 0)
		return;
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
