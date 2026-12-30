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
 * finger's tap on a page open it.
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

/* The room of a host and of the words of a day. */
#define LIBRARY_HOST_MAX	512U
#define LIBRARY_WORDS_MAX	128U

/* The key F, which goes to the search with Control. */
#define LIBRARY_KEY_F		33U

/* The widgets' numbers. */
#define LIBRARY_ID_SEARCH	1U
#define LIBRARY_ID_LIST		2U

static void view_rects(const struct kl_style *style, int width, int height, struct kl_rect *panel, struct kl_rect *search, struct kl_rect *list);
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
static void view_open(const struct library_view *view, long index, enum library_act_kind kind, struct library_act *act);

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
	struct kl_rect list;
	struct kl_rect area;
	const char *status;

	/* Nothing is chosen until a row says so. */
	act->kind = LIBRARY_ACT_NONE;
	act->url = NULL;
	view->redraw = 0;

	/* The keyboard goes where the last change asked. */
	if (view->focus_wanted != 0U)
		kl_ui_set_focus(ui, view->focus_wanted, 0U);
	view->focus_wanted = 0U;
	view_to_list(view, ui, now_us);

	/* What a key asked for is the selected page's, when there is one still. */
	if (view->opening != LIBRARY_ACT_NONE)
		view_open(view, view->list.selected, view->opening, act);
	view->opening = LIBRARY_ACT_NONE;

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

	/* The panel and the search at its top. */
	view_rects(style, width, height, &panel, &search, &list);
	kl_panel(style, &panel, 0);
	view_search(view, ui, style, &search, now_us);

	/* A word in place of the list, or the rows. */
	status = view_status(view);
	if (status != NULL) {
		area = list;
		area.width -= LIBRARY_ROW_BAR;
		view_message(style, &area, status);
	} else {
		view_list(view, ui, style, &list, panel.width - 2 * LIBRARY_PADDING, act);
	}

	/* The frame's end, whether something still moves, and where the keyboard is now. */
	view->typing = kl_ui_has_focus(ui, LIBRARY_ID_SEARCH, 0U);
	view->moving = kl_ui_end(ui, now_us);
}

/*
 * Takes a key no widget took: the down arrow moves to the list, Control with
 * F goes to the search with its words selected, and Control with Enter opens
 * the selected page behind.
 */
int
library_view_key(
	struct library_view *view,
	const struct kl_event *event)
{
	long first;

	/* Only a key is the view's. */
	if (event->kind != KL_EVENT_KEY)
		return 0;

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
	struct kl_rect list;
	const char *status;
	long index;

	/* No rows while a word stands in their place. */
	status = view_status(view);
	if (status != NULL)
		return -1;

	/* The point has to be inside the list, beside its scroll bar's room. */
	view_rects(style, width, height, &panel, &search, &list);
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

/* Places the panel, the search at its top and the list below it. */
static void
view_rects(
	const struct kl_style *style,
	int width,
	int height,
	struct kl_rect *panel,
	struct kl_rect *search,
	struct kl_rect *list)
{
	/* The panel, the window less its edges. */
	panel->x = LIBRARY_MARGIN;
	panel->y = LIBRARY_MARGIN;
	panel->width = width - 2 * LIBRARY_MARGIN;
	panel->height = height - 2 * LIBRARY_MARGIN;

	/* The search across the top. */
	search->x = panel->x + LIBRARY_PADDING;
	search->y = panel->y + LIBRARY_PADDING;
	search->width = panel->width - 2 * LIBRARY_PADDING;
	search->height = style->theme->control_height;

	/* The list takes the rest; its scroll bar stands in the padding. */
	list->x = search->x;
	list->y = search->y + search->height + LIBRARY_GAP;
	list->width = search->width + LIBRARY_ROW_BAR;
	list->height = panel->y + panel->height - LIBRARY_PADDING - list->y;
	if (list->height < 0)
		list->height = 0;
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
	view_open(view, activated, kind, act);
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

/* Says a row's page is to be opened, when the row is a page. */
static void
view_open(
	const struct library_view *view,
	long index,
	enum library_act_kind kind,
	struct library_act *act)
{
	const struct library_row *entry;

	/* Only a page opens. */
	if (index < 0 || (size_t)index >= view->rows.count)
		return;
	entry = &view->rows.rows[index];
	if (entry->heading)
		return;
	act->kind = kind;
	act->url = view->visits.visits[entry->visit].url;
}
