/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar's view (WS155 p000; calendar.h).
 *
 * Three panes in Files' style: on the compositor's glass they are cards apart,
 * reaching the window's edges, with no ground between (the desktop shows
 * through); on an opaque window, white cards on a quiet blue ground.  At
 * the left the sidebar -- the places (Month View, Today, Search,
 * Settings), the calendars with their colors to show or hide, and a small
 * card of encouragement; in the middle the bar of the view (back and
 * forward a month, Today, Month / Week / Day, the search) over the months
 * one under another, Sunday's column a faint red and Saturday's a faint
 * blue, today in the accent, each day's events as small pills of their
 * calendar's color and its memos as outlined pills with a note; at the
 * right the panel to add an event -- a card for each kind with its icon in
 * 3D, to drag onto a date -- over the application's one memo (dragged by
 * its header onto a date, a copy is kept there as a memo) and the day
 * chosen: a small desk calendar in 3D, the date, and its events and memos
 * in full.  An item opens in the editor (to change, keep or delete it)
 * with a double click or tap on its pill in the months, or a click on its
 * row in the card of the day, the week or the day (ws155-p006); a click or
 * tap on a day where it has no item -- in the months, the week or the day
 * -- opens the editor on a new event of that day.  A kind of event dropped
 * on a day -- a cell of the months, a grey day of the month before or
 * after, or a column of the week or the day -- is kept there at once as an
 * event of the whole day and opened in the editor; Cancel leaves it kept,
 * Delete removes it.
 * A window too narrow for the panel shows the editor as a card over the
 * months, which takes every click on them while it is open.
 *
 * The motion is little and calm: the small desk calendar's page turns
 * over when the day chosen changes, and the cell something is dropped on
 * sinks for a moment.  Nothing moves by itself; with the motion reduced,
 * every change is at once.
 */

#include "calendar.h"
#include "labels.h"
#include "editor.h"
#include "event-text.h"
#include "model.h"

#include "userland/desktop/typed-log.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Pi. */
#define CAL_PI			3.14159265f

/*
 * The cards reach the window's edges, lining up with the floating titlebar.
 * Default pane widths, the minimum middle width before panes shrink, and the
 * narrow-window overlay editor card's fixed inset and width.
 */
#define CAL_SIDEBAR		212
#define CAL_PANEL		300
#define CAL_MAIN_LEAST		544

/* The widths under which the panel, and then the sidebar, are not shown. */
#define CAL_NO_PANEL		1020
#define CAL_NO_SIDEBAR		760

/* The months: the bar over them, the days' row, a month's heading, the margin, the least height of a cell. */
#define CAL_WEEKDAYS		30
#define CAL_HEADING		52
#define CAL_GRID_PAD		12
#define CAL_CELL_MIN		84

/* The line under the days' names: its height. */
#define CAL_NOTE		22

/*
 * The sidebar: where its scrolling part starts under the line after the
 * places, a calendar's row and the step to the next, an account's heading,
 * the room under the last row, and the room of an account's mark.
 */
#define CAL_SIDE_TOP		147
#define CAL_SIDE_ROW		32
#define CAL_SIDE_STEP		34
#define CAL_SIDE_HEADING	30
#define CAL_SIDE_BOTTOM		8
#define CAL_SIDE_MARK		24

/* An event's pill: its height and the space between. */
#define CAL_PILL		18
#define CAL_PILL_GAP		3

/* The panel's cards of the kinds of event, and the size of their icons. */
#define CAL_ICON		56

/* The 3D target's factor over the picture, and the desk calendar's distance from the camera. */
#define CAL_SUPERSAMPLE		2
#define CAL_DESK_DISTANCE	6.4f

/* The motion's times: a page's turn, a cell's sink, a frame while something moves. */
#define CAL_FLIP_US		560000U
#define CAL_SINK_US		300000U
#define CAL_MOVING_MS		16

/* The memo: its header's and its words' heights, and the small desk calendar of the day chosen. */
#define CAL_MEMO_HEADER		30
#define CAL_MEMO_HEIGHT		150
#define CAL_MEMO_LEAST		60
#define CAL_DAY_MIN		(CAL_DAY_DESK_HEIGHT + 44)
#define CAL_DAY_DESK_WIDTH	76
#define CAL_DAY_DESK_HEIGHT	88

/* How far a press on a kind's card moves before it is a drag, and how long a notice shows. */
#define CAL_DRAG_START		6.0
#define CAL_NOTICE_US		4000000U

/* A page's picture. */
#define CAL_PAGE_WIDTH		240
#define CAL_PAGE_HEIGHT		272

/* The most events a cell lists. */
#define CAL_DAY_EVENTS		16U

/* The widgets' ids. */
#define CAL_ID_PREVIOUS		1U
#define CAL_ID_NEXT		2U
#define CAL_ID_TODAY		3U
#define CAL_ID_SEGMENT		4U
#define CAL_ID_SIDE		5U
#define CAL_ID_MORE		6U
#define CAL_ID_PLACE		7U
#define CAL_ID_LIST		8U
#define CAL_ID_ADD_LIST		9U
#define CAL_ID_GRID		10U
#define CAL_ID_CELL		11U
#define CAL_ID_KIND		12U
#define CAL_ID_CUSTOM		13U
#define CAL_ID_MEMO_GRIP	14U
#define CAL_ID_MEMO_TEXT	15U
#define CAL_ID_DAY_ITEM		16U
#define CAL_ID_LIST_ITEM	25U
#define CAL_ID_DAY_BLANK	27U
#define CAL_ID_ACCOUNT		21U
#define CAL_ID_PANE		0xfd00U



/* What is under a point in a month's cell: no item, an item's pill, or "+N more". */
#define VIEW_PILL_NONE		0
#define VIEW_PILL_ITEM		1
#define VIEW_PILL_MORE		2

/* The part of a title's room that a change's mark takes. */
#define VIEW_MARK_ROOM		12


/* The colors: the ground (the dark appearance's is the theme's), the cards, Sunday's and Saturday's, the text of their numbers. */
#define CAL_COLOR_GROUND_TOP	kl_theme_choose(KL_RGB(0xeef4fd), kl_theme_default()->ground_top)
#define CAL_COLOR_GROUND_BOTTOM	kl_theme_choose(KL_RGB(0xdde8f8), kl_theme_default()->ground_bottom)
#define CAL_COLOR_CARD		kl_theme_choose(KL_RGBA(0xffffff, 238), KL_RGBA(0x262b34, 238))
#define CAL_COLOR_KIND_GLASS	kl_theme_choose(KL_RGBA(0xffffff, 110), KL_RGBA(0x2a2f38, 110))
#define CAL_COLOR_MEMO		KL_RGB(0xf59e0b)
#define CAL_COLOR_MEMO_EDGE	KL_RGBA(0x64748b, 120)
#define CAL_COLOR_SUNDAY	KL_RGBA(0xe5484d, 12)
#define CAL_COLOR_SATURDAY	KL_RGBA(0x2f7cf6U, 12)
#define CAL_COLOR_SUNDAY_TEXT	KL_RGB(0xd2434a)
#define CAL_COLOR_SATURDAY_TEXT	KL_RGB(0x2b6fd6)
#define CAL_COLOR_WHITE		KL_RGB(0xffffff)

/* The ink of the small desk calendar, whose paper is white in every appearance: the day's number, and the day of the week. */
#define CAL_COLOR_PAPER_TEXT	KL_RGB(0x1e2632)
#define CAL_COLOR_PAPER_SOFT	KL_RGB(0x56606f)

/* Where the parts of a frame are. */
struct view_layout {
	struct kl_rect sidebar;
	struct kl_rect main;
	struct kl_rect panel;
	struct kl_rect topbar;
	struct kl_rect weekdays;
	struct kl_rect note;
	struct kl_rect grid;
};

/* The places of the sidebar. */
static const char *const view_places[] = { "Month View", "Today" };
static const enum kl_icon view_place_icons[] = { KL_ICON_GRID, KL_ICON_RECENTS };

/* The kinds of event of the panel, in the icons' order, with what each holds and its calendar. */
static const char *const view_kinds[] = { "Work", "Personal", "Study", "Family" };
static const char *const view_kind_lines[] = { "Meeting, Task, Deadline", "Health, Hobby, Errand", "Class, Exam, Reading", "Birthday, School, Trip" };
static const enum cal_list view_kind_lists[] = { CAL_WORK, CAL_PERSONAL, CAL_STUDY, CAL_FAMILY };


/* The views of the bar. */
static const char *const view_segments[] = { "Month", "Week", "Day" };

/* Card gap and corner radius for opaque (0) and glass (1) looks. */
static const struct pn_look view_looks[2] = {
	{ 12, 16.0f },
	{ 8, 16.0f }
};

/*
 * Resizable pane specifications in shrink order: the right-hand panel
 * shrinks before the left-hand calendars sidebar when room runs short.
 */
static const struct pn_spec view_pane_specs[2] = {
	{ "calendar.pane.panel", PN_RIGHT, 280, 460 },
	{ "calendar.pane.calendars", PN_LEFT, 180, 320 }
};

static void view_layout(const struct cal_view *view, int width, int height, struct view_layout *layout);
static void view_card(const struct cal_view *view, const struct kl_style *style, const struct kl_rect *rect, kl_color veil);
static void view_ground(struct cal_view *view, const struct kl_style *style, const struct view_layout *layout, int width, int height);
static void view_ground_draw(const struct cal_view *view, const struct kl_style *style, const struct view_layout *layout, int width, int height);
static void view_redraw_day(struct cal_view *view, const struct cal_date *before);
static void view_sidebar(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_side_calendars(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *region, uint64_t now_us);
static void view_calendar_row(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *region, int y, size_t index, const struct cal_calendar *calendar, const char *name, kl_color color, int shown);
static void view_account_heading(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *region, int y, size_t index, uint64_t now_us);
static void view_offline_mark(struct kl_canvas *canvas, float x, float y, kl_color color);
static unsigned view_side_hit(struct kl_ui *ui, const struct kl_rect *region, uint32_t id, uint32_t index, const struct kl_rect *rect);
static void view_choose(struct cal_view *view, const char *key, int shown);
static void view_unhide(struct cal_view *view, unsigned list);
static void view_topbar(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_weekdays(const struct kl_style *style, const struct kl_rect *area);
static void view_month_heading(const struct kl_style *style, int x, int y, const struct cal_date *first);
static void view_grid(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_cell(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *cell, const struct kl_rect *band, const struct cal_date *date, int inside, uint64_t now_us);
static void view_panel(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_desk(struct cal_view *view, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static int view_page(struct cal_view *view, const struct kl_style *style, int index, const struct cal_date *date);
static void view_keep_under(struct cal_view *view, const struct kl_style *style, const struct kl_rect *area);
static void view_let_go(struct cal_view *view, int kind, double x, double y, uint64_t now_us);
static unsigned view_drag_source(struct cal_view *view, struct kl_ui *ui, uint32_t id, int kind, const struct kl_rect *rect, uint64_t now_us);
static int view_memo(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int top, int height, uint64_t now_us);
static void view_chosen_day(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *card, uint64_t now_us);
static void view_blank(struct cal_view *view, const struct cal_date *date, uint64_t now_us);
static void view_open(struct cal_view *view, const struct view_entry *entry, const struct cal_date *date, uint64_t now_us);
static void view_list(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static int view_kind_cards(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_memo_drop(struct cal_view *view, const struct cal_date *date, uint64_t now_us);
static void view_note_icon(struct kl_canvas *canvas, float x, float y, float size);
static int view_words(const struct kl_style *style, const char *text, int x, int y, int width, unsigned pixels, kl_color color, int draw);
static void view_ghost(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style);
static size_t view_day(const struct cal_view *view, const struct cal_date *date, struct view_entry *entries, size_t size);
static int view_marks(const struct kl_style *style, const struct view_entry *entry, int right, int middle);
static void view_model_show(const struct cal_view *view);
static void view_show(struct cal_view *view, const struct cal_date *date, uint64_t now_us);
static void view_drop(struct cal_view *view, unsigned list, const struct cal_date *date, uint64_t now_us);
static int view_add(struct cal_view *view, const struct cal_item *item, uint64_t now_us, long *kept);
static unsigned view_first_list(const struct cal_view *view);
static const struct cal_cell *view_text_target(const struct cal_view *view, double x, double y);
static int view_under_card(const struct cal_view *view, double x, double y);
static const struct cal_cell *view_target(const struct cal_view *view, double x, double y);
static void view_target_mark(const struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *rect);
static int view_month_top(const struct cal_view *view, int index, int cell_height);
static int view_month_rows(const struct cal_view *view, int index, struct cal_date *first);
static int view_cell_height(const struct kl_rect *grid, int noted);
static int view_in_clip(const struct kl_canvas *canvas, const struct kl_rect *rect);
static int view_pill_at(struct cal_view *view, struct kl_ui *ui, const struct kl_rect *cell, const struct cal_date *date, struct view_entry *found);
static void view_centred(const struct kl_style *style, int cx, int baseline, const char *text, unsigned pixels, int bold, kl_color color);
static void view_centred_fit(const struct kl_style *style, int cx, int baseline, const char *text, unsigned pixels, int bold, int max_width, kl_color color);
static float view_ease(float t);

/*
 * Makes the view's state for a day as today: the day chosen and shown is
 * today, the months go six before and after it, the icons are drawn.
 */
int
cal_view_init(
	struct cal_view *view,
	const struct cal_date *today,
	uint64_t now_us)
{
	struct r3_target target;
	struct r3_matrix turn;
	struct r3_matrix tilt;
	struct r3_matrix place;
	int error;
	int i;

	/* The days. */
	memset(view, 0, sizeof(view[0]));
	view->today = *today;
	view->selected = *today;
	view->shown = *today;
	view->first_month = *today;
	view->first_month.day = 1;
	cal_add_months(&view->first_month, -(CAL_MONTHS / 2));
	view->scroll_to = CAL_MONTHS / 2 + 1;
	view->scroll_glide = 0;
	view->dragging = -1;
	view->started_us = now_us;
	view->edit_index = -1;
	kl_text_area_set(&view->memo, cal_store_memo());

	/* Initializes the resizable pane state for the panel and sidebar. */
	error = pn_init(&view->panes, view_pane_specs, 2U, CAL_MAIN_LEAST, CAL_ID_PANE);
	if (error != 0)
		return error;

	/* The months' scroll, down only. */
	error = kl_scroll_init(&view->scroll, KL_SCROLL_Y);
	if (error != 0)
		return error;

	/* The editor's scroll, down only. */
	error = kl_scroll_init(&view->edit_scroll, KL_SCROLL_Y);
	if (error != 0) {
		kl_scroll_release(&view->scroll);
		return error;
	}

	/* The sidebar's scroll, down only. */
	error = kl_scroll_init(&view->side_scroll, KL_SCROLL_Y);
	if (error != 0) {
		kl_scroll_release(&view->edit_scroll);
		kl_scroll_release(&view->scroll);
		return error;
	}

	/* The page of the changes that could not be made. */
	error = cal_sheet_init(&view->sheet);
	if (error != 0) {
		kl_scroll_release(&view->side_scroll);
		kl_scroll_release(&view->edit_scroll);
		kl_scroll_release(&view->scroll);
		return error;
	}

	/* The mesh the 3D things are made in. */
	view->mesh = malloc(sizeof(view->mesh[0]));
	if (view->mesh == NULL) {
		cal_sheet_release(&view->sheet);
		kl_scroll_release(&view->side_scroll);
		kl_scroll_release(&view->edit_scroll);
		kl_scroll_release(&view->scroll);
		return ENOMEM;
	}

	/* The icons of the kinds, drawn once in 3D, twice as large and averaged down. */
	error = r3_target_init(&target, CAL_ICON * CAL_SUPERSAMPLE, CAL_ICON * CAL_SUPERSAMPLE);
	if (error != 0) {
		cal_view_release(view);
		return error;
	}

	/* Each kind's icon. */
	for (i = 0; i < SC_ICONS; i++) {
		/* The icon's picture. */
		error = kl_image_create(&view->icons[i], CAL_ICON, CAL_ICON);
		if (error != 0)
			break;

		/* Turned a little to show its sides, and lit from the upper left. */
		r3_target_clear(&target);
		target.focal = (float)target.width * 1.9f;
		r3_rotate_y(&turn, -0.5f);
		r3_rotate_x(&tilt, 0.32f);
		r3_translate(&place, 0.0f, 0.0f, 4.2f);
		r3_combine(&tilt, &turn, &turn);
		r3_combine(&place, &turn, &turn);
		sc_mesh_clear(view->mesh);
		sc_icon(view->mesh, (enum sc_icon)i);
		sc_draw(&target, view->mesh, &turn, NULL);
		r3_resolve(&target, CAL_SUPERSAMPLE, &view->icons[i]);
	}

	/* The target goes; a picture not made fails the view. */
	r3_target_release(&target);
	if (error != 0) {
		cal_view_release(view);
		return error;
	}

	/* Succeeded: the first frame draws the rest. */
	cal_log("READY today=%04d-%02d-%02d", today->year, today->month, today->day);
	return 0;
}

/*
 * Frees what the view's state holds.
 */
void
cal_view_release(
	struct cal_view *view)
{
	int i;

	/* The pictures. */
	for (i = 0; i < SC_ICONS; i++)
		kl_image_release(&view->icons[i]);
	for (i = 0; i < SC_TEXTURES; i++)
		kl_image_release(&view->pages[i]);
	kl_image_release(&view->picture);
	kl_image_release(&view->under);
	kl_image_release(&view->ground);

	/* The 3D target, the mesh and the scroll. */
	r3_target_release(&view->target);
	free(view->mesh);
	view->mesh = NULL;
	kl_scroll_release(&view->scroll);
	kl_scroll_release(&view->edit_scroll);
	kl_scroll_release(&view->side_scroll);
	cal_sheet_release(&view->sheet);

	/* The accounts of the sidebar. */
	free(view->accounts);
	view->accounts = NULL;
	view->account_count = 0;

	/* The event the editor opened. */
	editor_release(view);
}

/*
 * Carries out an action of the menu, a key or a button.
 */
void
cal_view_action(
	struct cal_view *view,
	unsigned action,
	uint64_t now_us)
{
	struct cal_date date;

	/* Each action. */
	switch (action) {
	case CAL_ACTION_TODAY:
		/* Today chosen, its month brought into view. */
		cal_view_select(view, &view->today, now_us);
		cal_view_reveal(view, &view->today);
		break;
	case CAL_ACTION_PREVIOUS:
	case CAL_ACTION_NEXT:
		/* The day chosen a month back or on, its month brought into view. */
		date = view->selected;
		if (action == CAL_ACTION_PREVIOUS)
			cal_add_months(&date, -1);
		else
			cal_add_months(&date, 1);
		cal_view_select(view, &date, now_us);
		view->scroll_to = cal_month_index(&view->first_month, &date) + 1;
		view->scroll_glide = 1;
		break;
	case CAL_ACTION_MOTION:
		/* The motion reduced or brought back (a page turning ends at once). */
		if (view->reduce_motion)
			view->reduce_motion = 0;
		else
			view->reduce_motion = 1;
		if (view->flipping) {
			view->flipping = 0;
			view->shown = view->flip_to;
		}

		/* A cell sinking comes back at once. */
		view->sinking = 0;
		cal_log("MOTION reduced=%d", view->reduce_motion);
		break;
	case CAL_ACTION_QUIT:
		view->quit = 1;
		break;
	default:
		break;
	}
}

/*
 * Chooses a day and brings its month into view (a day asked from outside:
 * a notification or the command line).
 */
void
cal_view_show(
	struct cal_view *view,
	const struct cal_date *date,
	uint64_t now_us)
{
	cal_view_select(view, date, now_us);
	cal_view_reveal(view, date);
}

/*
 * Draws the words of the interface again after the display's language
 * changed: the pages of the desk calendar are made anew.
 */
void
cal_view_language(
	struct cal_view *view)
{
	memset(view->page_dates, 0, sizeof(view->page_dates));
	view->picture_still = 0;
	view->desk_valid = 0;
}

/*
 * Takes a key no widget took: the arrows move the day chosen by a day or a
 * week, Page Up and Page Down by a month, T goes to today.
 */
void
cal_view_key(
	struct cal_view *view,
	uint32_t key,
	unsigned modifiers,
	uint64_t now_us)
{
	struct cal_date date;
	int days;
	int index;

	/* Esc on one of the editor's pages goes back to the event; on the page of changes, back or out. */
	if (key == KL_KEY_ESC && view->editing && editor_escape(view))
		return;
	if (key == KL_KEY_ESC && cal_sheet_escape(view))
		return;

	/* The keys with a modifier are the menu's. */
	if ((modifiers & (KL_MOD_CTRL | KL_MOD_ALT | KL_MOD_SUPER)) != 0U)
		return;

	/* Each key. */
	days = 0;
	switch (key) {
	case KL_KEY_LEFT:
		days = -1;
		break;
	case KL_KEY_RIGHT:
		days = 1;
		break;
	case KL_KEY_UP:
		days = -7;
		break;
	case KL_KEY_DOWN:
		days = 7;
		break;
	case KL_KEY_PAGEUP:
		cal_view_action(view, CAL_ACTION_PREVIOUS, now_us);
		return;
	case KL_KEY_PAGEDOWN:
		cal_view_action(view, CAL_ACTION_NEXT, now_us);
		return;
	case 20U:
		/* T. */
		cal_view_action(view, CAL_ACTION_TODAY, now_us);
		return;
	default:
		return;
	}

	/* The day moved, within the months shown. */
	date = view->selected;
	cal_add_days(&date, days);
	index = cal_month_index(&view->first_month, &date);
	if (index < 0 || index >= CAL_MONTHS)
		return;

	/* Chosen; a new month comes into view. */
	if (date.month != view->selected.month) {
		view->scroll_to = index + 1;
		view->scroll_glide = 1;
	}

	/* The day chosen. */
	cal_view_select(view, &date, now_us);
}

/*
 * Draws a frame of the view in a window of a size, between the caller's
 * kl_ui_begin and kl_ui_end, and takes what the input did to its widgets.
 */
void
cal_view_draw(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us)
{
	struct view_layout layout;
	struct cal_date selected;
	struct kl_rect between;
	const struct pn_look *look;
	int normal[2];
	unsigned shown;
	uint64_t hidden;
	long edit_index;
	int editing;
	int sheet;
	int mode;
	int same;

	/* What a click in the frame may change of what was drawn before it (the panel is drawn before the months). */
	view->drag_source_count = 0U;
	selected = view->selected;
	hidden = view->hidden;
	edit_index = view->edit_index;
	editing = view->editing;
	mode = view->mode;

	/* A page that has turned shows its new day. */
	if (view->flipping && now_us - view->flip_us >= CAL_FLIP_US) {
		view->flipping = 0;
		view->shown = view->flip_to;
	}

	/* A cell that has sunk comes back. */
	if (view->sinking && now_us - view->sink_us >= CAL_SINK_US)
		view->sinking = 0;

	/* Computes current pane widths for this window size and look before laying out cards. */
	look = cal_view_look(view);
	normal[CAL_PANE_PANEL] = CAL_PANEL;
	normal[CAL_PANE_CALENDARS] = CAL_SIDEBAR;
	shown = 0U;
	if (width >= CAL_NO_PANEL)
		shown |= 1U << CAL_PANE_PANEL;
	if (width >= CAL_NO_SIDEBAR)
		shown |= 1U << CAL_PANE_CALENDARS;
	pn_layout(&view->panes, width, look->gap, normal, shown);

	/* The ground and the cards, from their picture. */
	view_layout(view, width, height, &layout);
	view_ground(view, style, &layout, width, height);

	/* What is on the sidebar's card and its gap handle, when there is room for it. */
	if (layout.sidebar.width > 0) {
		view_sidebar(view, ui, style, &layout.sidebar, now_us);
		between.x = layout.sidebar.x + layout.sidebar.width;
		between.y = layout.sidebar.y;
		between.width = layout.main.x - between.x;
		between.height = layout.sidebar.height;
		pn_handle(&view->panes, ui, style, CAL_PANE_CALENDARS, &between);
	}

	/*
	 * The panel, when there is room for it, before the months: a drop it
	 * takes (on the cells of the frame shown) is in the months drawn next.
	 * What the last frame kept under the desk calendar stays kept only
	 * while the desk calendar is in the frame (view_desk), and the card of
	 * the day chosen is known only while it is drawn.
	 */
	view->desk_seen = 0;
	memset(&view->day_card, 0, sizeof(view->day_card));
	if (layout.panel.width > 0)
		view_panel(view, ui, style, &layout.panel, now_us);
	if (!view->desk_seen)
		view->desk_valid = 0;

	/* On the months' card: its bar, the days of the week, the months. */
	view_topbar(view, ui, style, &layout.topbar, now_us);
	if (view->mode == CAL_MODE_MONTH) {
		view_weekdays(style, &layout.weekdays);
		if (layout.note.height > 0)
			(void)kl_text_draw_fit(style->text, style->canvas, layout.note.x + CAL_GRID_PAD + 4, layout.note.y + 15, view->range_note, 11U, 0, layout.note.width - 2 * CAL_GRID_PAD, style->theme->text_secondary);
		view_grid(view, ui, style, &layout.grid, now_us);
	} else {
		view->cell_count = 0;
		view_list(view, ui, style, &layout.grid, now_us);
	}

	/* Registers the right-hand panel's gap handle after the middle view for Tab order. */
	if (layout.panel.width > 0) {
		between.x = layout.main.x + layout.main.width;
		between.y = layout.panel.y;
		between.width = layout.panel.x - between.x;
		between.height = layout.panel.height;
		pn_handle(&view->panes, ui, style, CAL_PANE_PANEL, &between);
	}

	/* An event being edited with no room for the panel: the editor over the months; else the page of changes. */
	if (view->editing && layout.panel.width == 0)
		editor_over(view, ui, style, &layout.main, now_us);
	else
		view->edit_card.width = 0;
	sheet = cal_sheet_shown(view, now_us);
	if (sheet && layout.panel.width == 0)
		cal_sheet_over(view, ui, style, &layout.main, now_us);

	/* A kind of event being dragged, over everything. */
	view_ghost(view, ui, style);

	/* Over the bottom of the months: while a text is dragged off the days, what a drop there does; else the notice while it shows. */
	if (view->text_over && view_text_target(view, view->text_x, view->text_y) == NULL)
		kl_chip(style, layout.main.x + layout.main.width / 2, layout.main.y + layout.main.height - 16, kl_tr("Drop to use the date in the text"));
	else if (view->notice[0] != '\0' && now_us < view->notice_until)
		kl_chip(style, layout.main.x + layout.main.width / 2, layout.main.y + layout.main.height - 16, view->notice);

	/* Draws any active pane hover bar, focus ring, or drag line over the cards. */
	pn_over(&view->panes, style);

	/*
	 * A click that opened or closed the editor, or changed what the months
	 * show asks for the whole view again: what was drawn before it (the
	 * panel) shows the old, and the frames of the desk calendar alone that
	 * follow would keep it (ws210-p014).
	 */
	view->redraw_count = 0;
	if (hidden != view->hidden || edit_index != view->edit_index)
		view->again = 1;
	if (editing != view->editing || mode != view->mode)
		view->again = 1;

	/*
	 * A click that chose another day in the months, and nothing else: the
	 * parts it changed are drawn again in the same frame (ws210-p014,
	 * 2026-10-12: the whole view drawn again in the next one made a click
	 * show on the Pi 4 some 800 ms late); with something else, the whole
	 * view again.
	 */
	same = cal_same_day(&selected, &view->selected);
	if (!same) {
		if (view->again || view->mode != CAL_MODE_MONTH) {
			view->again = 1;
		} else {
			view_redraw_day(view, &selected);
		}
	}
}

/*
 * Takes the accounts the sidebar lists from now on (copied), and asks for the
 * whole view again.  Returns 0, or ENOMEM with the accounts as before.
 */
int
cal_view_accounts(
	struct cal_view *view,
	const struct cal_account *accounts,
	size_t count)
{
	struct cal_account *copy;

	/* The copy. */
	copy = NULL;
	if (count != 0U) {
		copy = malloc(count * sizeof(copy[0]));
		if (copy == NULL)
			return ENOMEM;
		memcpy(copy, accounts, count * sizeof(copy[0]));
	}

	/* In place of the ones before. */
	free(view->accounts);
	view->accounts = copy;
	view->account_count = count;
	view->again = 1;

	/* Succeeded: the next frame lists them. */
	return 0;
}

/*
 * Shows or hides a calendar of this computer, as it was kept.
 */
void
cal_view_hide(
	struct cal_view *view,
	unsigned list,
	int hidden)
{
	char key[CAL_KEY_ROOM];

	view->hidden &= ~((uint64_t)1 << list);
	if (hidden)
		view->hidden |= (uint64_t)1 << list;
	(void)snprintf(key, sizeof(key), "local/%s", cal_list_name(list));
	cal_model_show(key, !hidden);
	view->again = 1;
}

/*
 * Takes the oldest choice the view was asked to keep.  Returns 1, or 0 when
 * there is none.
 */
int
cal_view_take_choice(
	struct cal_view *view,
	struct cal_choice *choice)
{
	if (view->choice_count == 0U)
		return 0;
	*choice = view->choices[0];
	view->choice_count--;
	memmove(&view->choices[0], &view->choices[1], view->choice_count * sizeof(view->choices[0]));

	return 1;
}

/*
 * Gives the number, in the accounts' snapshot, of the account's turn pressed
 * since the last time: 1 with it, or 0.
 */
int
cal_view_take_open(
	struct cal_view *view,
	size_t *item)
{
	if (!view->open_asked)
		return 0;
	view->open_asked = 0;
	*item = view->open_item;

	return 1;
}

/*
 * Opens the editor on the account's turn pressed, with its event.
 */
void
cal_view_open(
	struct cal_view *view,
	const struct cal_opened *opened,
	uint64_t now_us)
{
	editor_open_account(view, opened, now_us);
	view->again = 1;
}

/*
 * Gives the wish of the editor not handed to the feed yet: 1 with it.
 */
int
cal_view_take_wish(
	struct cal_view *view,
	struct cal_wish **wish)
{
	return editor_take_wish(view, wish);
}

/*
 * Gives the web page the editor was asked to open: 1 with it.
 */
int
cal_view_take_link(
	struct cal_view *view,
	char *link,
	size_t room)
{
	return editor_take_link(view, link, room);
}

/*
 * Takes the feed's answer to the editor's wish.
 */
void
cal_view_wish_done(
	struct cal_view *view,
	int error,
	int half,
	uint64_t now_us)
{
	editor_wish_done(view, error, half, now_us);
}

/*
 * Sets the line under the days' names ("" for none), and asks for the whole
 * view again when it changed.
 */
void
cal_view_range_note(
	struct cal_view *view,
	const char *note)
{
	int order;

	order = strcmp(view->range_note, note);
	if (order == 0)
		return;
	(void)snprintf(view->range_note, sizeof(view->range_note), "%s", note);
	view->again = 1;
}

/*
 * Lists the parts of the view that stand on the compositor's glass (its cards)
 * for a window of a size, into up to capacity panels; returns how many.
 */
size_t
cal_view_panels(
	const struct cal_view *view,
	int width,
	int height,
	struct kl_glass_panel *panels,
	size_t capacity)
{
	struct view_layout layout;
	struct kl_rect cards[3];
	const struct pn_look *look;
	size_t count;

	/* Builds the glass panels from the cards laid out for the current look. */
	view_layout(view, width, height, &layout);
	look = cal_view_look(view);
	cards[0] = layout.sidebar;
	cards[1] = layout.main;
	cards[2] = layout.panel;
	count = pn_glass(cards, 3U, look->radius, panels, capacity);

	/* Reports how many glass panels were listed. */
	return count;
}

/*
 * Reports how long the window may wait for input (ms) before the next
 * frame is due by itself, or -1 for no time.
 */
int
cal_view_wait(
	const struct cal_view *view,
	uint64_t now_us)
{
	uint64_t left;

	/* A page turning, a cell sinking or a drag: every frame. */
	if (view->flipping || view->sinking || view->dragging >= 0)
		return CAL_MOVING_MS;

	/* A notice, until it goes. */
	if (view->notice[0] != '\0' && now_us < view->notice_until) {
		left = view->notice_until - now_us;
		return (int)(left / 1000U) + 1;
	}

	/* Nothing moves. */
	return -1;
}

/*
 * Reports whether something of the view moves by itself (a page turning,
 * a cell sinking, a card dragged), so that it wants frames while it does;
 * a notice that shows until a time does not (ws210-p014).
 */
int
cal_view_animating(
	const struct cal_view *view)
{
	/* A page turning, a cell sinking or a drag. */
	if (view->flipping || view->sinking || view->dragging >= 0)
		return 1;

	/* Nothing moves. */
	return 0;
}

/*
 * Reports whether the next frame may be the desk calendar's alone: only it
 * moves (it turns a page), and the last full frame kept what is under it.
 */
int
cal_view_desk_only(
	const struct cal_view *view)
{
	/* A cell sinking or a drag needs the whole frame. */
	if (view->sinking || view->dragging >= 0)
		return 0;

	/* The last frame kept what is under the desk calendar. */
	if (!view->desk_valid)
		return 0;

	/* Only the desk calendar moves. */
	return 1;
}

/*
 * Finds the cell of a day of the months the last frame drew at a point:
 * 1 with its part in the window, 0 when there is none there (a grey day
 * of another month and the columns of the week and the day are none, as
 * the window draws such a cell alone again).
 */
int
cal_view_cell_at(
	const struct cal_view *view,
	double x,
	double y,
	struct kl_rect *rect)
{
	const struct kl_rect *cell;
	size_t index;

	/* Only the months have cells that are drawn alone. */
	if (view->mode != CAL_MODE_MONTH)
		return 0;

	/* Each cell of the last frame. */
	for (index = 0; index < view->cell_count; index++) {
		/* A grey day of another month. */
		if (!view->cells[index].inside)
			continue;

		/* A cell away from the point. */
		cell = &view->cells[index].rect;
		if (x < (double)cell->x || x >= (double)(cell->x + cell->width))
			continue;
		if (y < (double)cell->y || y >= (double)(cell->y + cell->height))
			continue;

		/* Found. */
		*rect = *cell;
		return 1;
	}

	/* No cell there. */
	return 0;
}

/*
 * Draws a frame of the desk calendar alone over what the last full frame
 * kept under it (the rest of the canvas is as that frame left it); no
 * widget is drawn, so the caller does not begin or end a frame of input.
 */
void
cal_view_draw_desk(
	struct cal_view *view,
	const struct kl_style *style,
	uint64_t now_us)
{
	size_t row;
	size_t width;
	uint32_t *line;

	/* A page that has turned shows its new day. */
	if (view->flipping && now_us - view->flip_us >= CAL_FLIP_US) {
		view->flipping = 0;
		view->shown = view->flip_to;
	}

	/* What was under it, back on the canvas. */
	width = (size_t)view->desk_area.width;
	for (row = 0; row < (size_t)view->desk_area.height; row++) {
		line = style->canvas->pixels + ((size_t)view->desk_area.y + row) * style->canvas->stride + (size_t)view->desk_area.x;
		memcpy(line, view->under.pixels + row * view->under.stride, width * sizeof(line[0]));
	}

	/* The desk calendar over it (which keeps it again). */
	view_desk(view, style, &view->desk_area, now_us);
}

/* Reports the card gap and corner radius for the view's opaque or glass look. */
const struct pn_look *
cal_view_look(
	const struct cal_view *view)
{
	/* Selects the glass look when the window stands on compositor glass. */
	if (view->glass)
		return &view_looks[1];

	/* Selects the opaque card look otherwise. */
	return &view_looks[0];
}

/*
 * Lays out the cards in a window of a size: the sidebar, the months and
 * the panel side by side (the panel, then the sidebar, left out of a
 * narrow window), and the bar, the days' row and the months in the
 * middle one.
 */
static void
view_layout(
	const struct cal_view *view,
	int width,
	int height,
	struct view_layout *layout)
{
	const struct pn_look *look;
	int sidebar_width;
	int panel_width;
	int margin;
	int gap;
	int left;
	int right;

	/* No margin (the cards reach the window's edges), and the gap from the current look. */
	memset(layout, 0, sizeof(layout[0]));
	look = cal_view_look(view);
	margin = 0;
	gap = look->gap;

	/* The sidebar, when the window is wide enough and the pane is visible. */
	left = margin;
	sidebar_width = pn_width(&view->panes, CAL_PANE_CALENDARS);
	if (width >= CAL_NO_SIDEBAR && sidebar_width > 0) {
		layout->sidebar.x = margin;
		layout->sidebar.y = margin;
		layout->sidebar.width = sidebar_width;
		layout->sidebar.height = height - 2 * margin;
		left = margin + sidebar_width + gap;
	}

	/* The panel, when the window is wider still and the pane is visible. */
	right = width - margin;
	panel_width = pn_width(&view->panes, CAL_PANE_PANEL);
	if (width >= CAL_NO_PANEL && panel_width > 0) {
		layout->panel.x = width - margin - panel_width;
		layout->panel.y = margin;
		layout->panel.width = panel_width;
		layout->panel.height = height - 2 * margin;
		right = layout->panel.x - gap;
	}

	/* The months' card between them, with its bar, its days' row and the months. */
	layout->main.x = left;
	layout->main.y = margin;
	layout->main.width = right - left;
	layout->main.height = height - 2 * margin;
	layout->topbar = layout->main;
	layout->topbar.height = CAL_TOPBAR;
	layout->weekdays = layout->main;
	layout->weekdays.y = layout->main.y + CAL_TOPBAR;
	layout->weekdays.height = CAL_WEEKDAYS;
	layout->grid = layout->main;
	layout->grid.y = layout->weekdays.y + CAL_WEEKDAYS;
	layout->grid.height = layout->main.height - CAL_TOPBAR - CAL_WEEKDAYS - 4;

	/* The line under the days' names, over the months only. */
	if (view->mode != CAL_MODE_MONTH || view->range_note[0] == '\0')
		return;
	layout->note = layout->grid;
	layout->note.height = CAL_NOTE;
	layout->grid.y += CAL_NOTE;
	layout->grid.height -= CAL_NOTE;
}

/*
 * Draws a card's ground: on glass a light veil (the compositor's glass is under
 * it, as under Files' panels), else nearly white with a soft shadow and an
 * edge.
 */
static void
view_card(
	const struct cal_view *view,
	const struct kl_style *style,
	const struct kl_rect *rect,
	kl_color veil)
{
	const struct pn_look *look;

	/* Uses the corner radius from the current look table. */
	look = cal_view_look(view);

	/* On glass, the veil alone. */
	if (view->glass) {
		kl_canvas_round(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, look->radius, veil);
		return;
	}

	/* Opaque: the shadow, the card and its edge. */
	kl_canvas_shadow(style->canvas, (float)rect->x, (float)rect->y + 2.0f, (float)rect->width, (float)rect->height, look->radius, 10.0f, style->theme->shadow);
	kl_canvas_round(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, look->radius, CAL_COLOR_CARD);
	kl_canvas_round_border(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, look->radius, 1.0f, style->theme->panel_edge);
}

/*
 * Draws the ground and the cards of a frame within the canvas's clip from
 * a picture of them made once for the window's size, the glass, the cards
 * and the colours (ws210-p014, 2026-10-12: drawn anew for each frame, they
 * were 75 ms of a whole frame's 200 on the Pi 4).  Without the picture,
 * they are drawn on the canvas.
 */
static void
view_ground(
	struct cal_view *view,
	const struct kl_style *style,
	const struct view_layout *layout,
	int width,
	int height)
{
	struct kl_style picture_style;
	struct kl_canvas canvas;
	struct kl_rect cards[3];
	struct kl_rect clip;
	kl_color colors[CAL_GROUND_COLORS];
	const uint32_t *from;
	uint32_t *to;
	size_t row;
	int pixel_width;
	int pixel_height;
	unsigned scale;
	int differ;
	int same;
	int error;

	pixel_width = style->canvas->width;
	pixel_height = style->canvas->height;
	scale = style->canvas->scale;

	/* The colours and the cards of the picture now. */
	colors[0] = CAL_COLOR_GROUND_TOP;
	colors[1] = CAL_COLOR_GROUND_BOTTOM;
	colors[2] = style->theme->glass_sidebar;
	colors[3] = style->theme->glass_content;
	colors[4] = style->theme->shadow;
	colors[5] = CAL_COLOR_CARD;
	colors[6] = style->theme->panel_edge;
	cards[0] = layout->sidebar;
	cards[1] = layout->panel;
	cards[2] = layout->main;

	/* The picture kept, when it was made for the same. */
	same = 0;
	if (view->ground_valid &&
	    view->ground.width == pixel_width &&
	    view->ground.height == pixel_height &&
	    view->ground_scale == scale &&
	    view->ground_glass == view->glass)
		same = 1;
	if (same) {
		differ = memcmp(view->ground_colors, colors, sizeof(colors));
		if (differ != 0)
			same = 0;
	}
	if (same) {
		differ = memcmp(view->ground_cards, cards, sizeof(cards));
		if (differ != 0)
			same = 0;
	}

	/* Made again otherwise: its pixels at the size, a canvas on them, the ground and the cards drawn on it. */
	if (!same) {
		view->ground_valid = 0;
		if (view->ground.width != pixel_width || view->ground.height != pixel_height) {
			kl_image_release(&view->ground);
			error = kl_image_create(&view->ground, pixel_width, pixel_height);
			if (error != 0) {
				view_ground_draw(view, style, layout, width, height);
				return;
			}
		}

		/* The canvas on the picture. */
		error = kl_canvas_init(&canvas, view->ground.pixels, view->ground.stride, pixel_width, pixel_height);
		if (error != 0) {
			view_ground_draw(view, style, layout, width, height);
			return;
		}
		kl_canvas_set_scale(&canvas, scale);

		/* Drawn, and kept for these. */
		picture_style = *style;
		picture_style.canvas = &canvas;
		view_ground_draw(view, &picture_style, layout, width, height);
		kl_canvas_release(&canvas);
		view->ground_valid = 1;
		view->ground_scale = scale;
		view->ground_glass = view->glass;
		memcpy(view->ground_colors, colors, sizeof(colors));
		memcpy(view->ground_cards, cards, sizeof(cards));
	}

	/* The part of the picture within the clip and the window. */
	clip = style->canvas->clip;
	if (clip.x + clip.width > pixel_width)
		clip.width = pixel_width - clip.x;
	if (clip.y + clip.height > pixel_height)
		clip.height = pixel_height - clip.y;
	if (clip.width <= 0 || clip.height <= 0)
		return;

	/* Copied onto the canvas, row by row. */
	for (row = 0; row < (size_t)clip.height; row++) {
		from = view->ground.pixels + ((size_t)clip.y + row) * view->ground.stride + (size_t)clip.x;
		to = style->canvas->pixels + ((size_t)clip.y + row) * style->canvas->stride + (size_t)clip.x;
		memcpy(to, from, (size_t)clip.width * sizeof(to[0]));
	}
}

/*
 * Draws the ground (clear on glass, else a quiet blue) and the cards of
 * the sidebar, the panel and the months, where there is room for them.
 */
static void
view_ground_draw(
	const struct cal_view *view,
	const struct kl_style *style,
	const struct view_layout *layout,
	int width,
	int height)
{
	struct kl_rect whole;

	/* The ground. */
	whole.x = 0;
	whole.y = 0;
	whole.width = width;
	whole.height = height;
	if (view->glass) {
		kl_canvas_clear(style->canvas);
	} else {
		kl_canvas_gradient(style->canvas, &whole, CAL_COLOR_GROUND_TOP, CAL_COLOR_GROUND_BOTTOM);
	}

	/* The sidebar's card, then the panel's, then the months'. */
	if (layout->sidebar.width > 0)
		view_card(view, style, &layout->sidebar, style->theme->glass_sidebar);
	if (layout->panel.width > 0)
		view_card(view, style, &layout->panel, style->theme->glass_content);
	view_card(view, style, &layout->main, style->theme->glass_content);
}

/*
 * Draws the sidebar: the application's mark and name and the places, which
 * stay, and under them the calendars to show or hide -- this computer's and
 * each account's -- which scroll when they do not fit.
 */
static void
view_sidebar(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct kl_rect row;
	struct kl_rect region;
	int clicked;
	int current;
	int x;
	int y;
	int i;

	/* The mark: a small page with a red band, and the name. */
	x = area->x + 16;
	y = area->y + 16;
	kl_canvas_round(style->canvas, (float)x, (float)y, 32.0f, 32.0f, 8.0f, style->theme->accent);
	kl_canvas_round(style->canvas, (float)x + 6.0f, (float)y + 7.0f, 20.0f, 19.0f, 4.0f, CAL_COLOR_WHITE);
	kl_canvas_round(style->canvas, (float)x + 6.0f, (float)y + 7.0f, 20.0f, 6.0f, 3.0f, KL_RGB(0xe5484d));
	cal_label_draw(style, x + 42, y + 22, kl_tr("Calendar"), 17U, 1, style->theme->text);

	/* The places. */
	y = area->y + 64;
	for (i = 0; i < 2; i++) {
		/* One place; Month View is the one shown. */
		row.x = area->x + 8;
		row.y = y;
		row.width = area->width - 16;
		row.height = 34;
		current = 0;
		if (i == 0)
			current = 1;
		clicked = kl_sidebar_item(ui, style, CAL_ID_PLACE, (uint32_t)i, &row, view_place_icons[i], kl_tr(view_places[i]), current);
		y += 36;

		/* Not clicked: nothing to do. */
		if (!clicked)
			continue;

		/* Today goes to today. */
		if (i == 1)
			cal_view_action(view, CAL_ACTION_TODAY, now_us);
	}

	/* The line under the places. */
	row.x = area->x + 16;
	row.y = y + 10;
	row.width = area->width - 32;
	row.height = 1;
	kl_canvas_fill(style->canvas, &row, style->theme->row_separator);

	/* The calendars, under the line to the card's bottom. */
	region.x = area->x;
	region.y = area->y + CAL_SIDE_TOP;
	region.width = area->width;
	region.height = area->height - CAL_SIDE_TOP;
	if (region.height > 0)
		view_side_calendars(view, ui, style, &region, now_us);
}

/*
 * Draws the calendars of the sidebar in the room under the places: this
 * computer's, each account's under its address, and the row that adds an
 * account; under them the card of encouragement, when all fits and there is
 * room for it.
 */
static void
view_side_calendars(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *region,
	uint64_t now_us)
{
	const struct cal_calendar *calendars;
	const struct cal_account *account;
	struct kl_rect row;
	struct kl_rect tip;
	const char *line;
	unsigned lists[CAL_LOCAL_MAX];
	size_t calendar_count;
	size_t local_count;
	size_t length;
	size_t at;
	size_t i;
	unsigned hit;
	unsigned list;
	kl_color color;
	int content;
	int scrolls;
	int shown;
	int y;

	/* The calendars of the picture, the accounts' after this computer's. */
	calendars = cal_picture_calendars(cal_model_take(), &calendar_count);

	/* The height of what there is, and whether it scrolls. */
	local_count = cal_lists_sorted(lists);
	content = 3 + CAL_SIDE_HEADING + (int)local_count * CAL_SIDE_STEP + CAL_SIDE_ROW + CAL_SIDE_BOTTOM;
	for (at = 0; at < view->account_count; at++)
		content += CAL_SIDE_HEADING + (int)view->accounts[at].count * CAL_SIDE_STEP;
	scrolls = 0;
	if (content > region->height)
		scrolls = 1;
	kl_scroll_set_size(&view->side_scroll, (double)region->width, (double)content, (double)region->width, (double)region->height);
	if (scrolls)
		kl_ui_scroll_region(ui, CAL_ID_SIDE, region, &view->side_scroll);
	kl_canvas_clip_push(style->canvas, region);

	/* This computer's calendars: a box of its color each, filled while shown; a click shows or hides it. */
	y = region->y + 3 - (int)view->side_scroll.y;
	y = kl_sidebar_section(style, region->x + 8, y, region->width - 16, kl_tr("On This Computer"));
	for (i = 0; i < local_count; i++) {
		list = lists[i];
		shown = 1;
		if ((view->hidden & ((uint64_t)1 << list)) != 0U)
			shown = 0;

		/* The color the picture shows it in: the user's choice, else its own. */
		color = cal_list_color(list);
		if (calendars != NULL && list < calendar_count && calendars[list].key[0] != '\0')
			color = calendars[list].color;
		view_calendar_row(view, ui, style, region, y, list, NULL, cal_list_label(list), color, shown);
		y += CAL_SIDE_STEP;
	}

	/* Each account's calendars under its address. */
	for (at = 0; at < view->account_count; at++) {
		account = &view->accounts[at];
		view_account_heading(view, ui, style, region, y, at, now_us);
		y += CAL_SIDE_HEADING;
		for (i = account->first; i < account->first + account->count; i++) {
			if (calendars != NULL && i < calendar_count)
				view_calendar_row(view, ui, style, region, y, i, &calendars[i], calendars[i].name, calendars[i].color, calendars[i].shown);
			y += CAL_SIDE_STEP;
		}
	}

	/* The row that adds an account: the ground under the pointer, a plus and the words. */
	row.x = region->x + 8;
	row.y = y;
	row.width = region->width - 16;
	row.height = CAL_SIDE_ROW;
	hit = view_side_hit(ui, region, CAL_ID_ADD_LIST, 0U, &row);
	if ((hit & KL_HIT_CLICKED) != 0U)
		view->ask = CAL_ACTION_ACCOUNTS;
	if ((hit & KL_HIT_HOT) != 0U)
		kl_canvas_round(style->canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 9.0f, style->theme->hover);
	kl_icon_draw(style->canvas, KL_ICON_PLUS, (float)row.x + 9.0f, (float)row.y + 7.0f, 18.0f, style->theme->text_secondary);
	(void)kl_text_draw_fit(style->text, style->canvas, row.x + 38, row.y + 21, kl_tr("Add Account..."), 14U, 0, row.width - 40, style->theme->text_secondary);

	/* The clip goes; a sidebar that scrolls shows its bar, and has no room for the card. */
	kl_canvas_clip_pop(style->canvas);
	if (scrolls) {
		(void)kl_scroll_draw_bars(&view->side_scroll, style->canvas, region, style->theme, now_us);
		return;
	}

	/* The card of encouragement at the bottom, when there is room. */
	tip.x = region->x + 12;
	tip.width = region->width - 24;
	tip.height = 122;
	tip.y = region->y + region->height - 12 - tip.height;
	if (tip.y < y + 44)
		return;
	kl_canvas_round(style->canvas, (float)tip.x, (float)tip.y, (float)tip.width, (float)tip.height, 14.0f, KL_RGBA(style->theme->accent, 22));
	kl_canvas_image(style->canvas, &view->icons[SC_ICON_STUDY], (float)tip.x + 8.0f, (float)tip.y + 6.0f, 40.0f, 40.0f, 0.0f, 1.0f);
	(void)kl_text_draw_fit(style->text, style->canvas, tip.x + 12, tip.y + 66, kl_tr("A more organized you"), 13U, 1, tip.width - 24, style->theme->text);
	line = kl_tr("Plan today for a brighter tomorrow.");
	length = kl_text_break(style->text, line, 12U, 0, tip.width - 24);
	(void)kl_text_draw(style->text, style->canvas, tip.x + 12, tip.y + 88, line, length, 12U, 0, style->theme->text_secondary);
	(void)kl_text_draw_fit(style->text, style->canvas, tip.x + 12, tip.y + 106, line + length, 12U, 0, tip.width - 24, style->theme->text_secondary);
}

/*
 * Draws a calendar's row at y: its box, filled with a check while shown, and
 * its name; a click shows or hides it and leaves the choice for the window.
 * calendar is an account's (NULL: this computer's, index its list).
 */
static void
view_calendar_row(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *region,
	int y,
	size_t index,
	const struct cal_calendar *calendar,
	const char *name,
	kl_color color,
	int shown)
{
	struct kl_rect row;
	char key[CAL_KEY_ROOM];
	unsigned hit;

	/* The row and its input. */
	row.x = region->x + 8;
	row.y = y;
	row.width = region->width - 16;
	row.height = CAL_SIDE_ROW;
	hit = view_side_hit(ui, region, CAL_ID_LIST, (uint32_t)index, &row);

	/* A click shows or hides it: an account's calendar in the model at once. */
	if ((hit & KL_HIT_CLICKED) != 0U) {
		shown = !shown;
		if (calendar == NULL) {
			view->hidden ^= (uint64_t)1 << index;
			(void)snprintf(key, sizeof(key), "local/%s", cal_list_name((unsigned)index));
			cal_log("LIST %s shown=%d", cal_list_log((unsigned)index), shown);
		} else {
			(void)snprintf(key, sizeof(key), "%s", calendar->key);
			cal_log("LIST calendar=%zu shown=%d", index, shown);
		}

		/* The model, the window's choice, and the whole view again. */
		cal_model_show(key, shown);
		view_choose(view, key, shown);
		view->again = 1;
	}

	/* The ground under the pointer. */
	if ((hit & KL_HIT_HOT) != 0U)
		kl_canvas_round(style->canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 9.0f, style->theme->hover);

	/* The box: filled with a check while shown, an outline while hidden. */
	if (shown) {
		kl_canvas_round(style->canvas, (float)row.x + 10.0f, (float)row.y + 8.0f, 16.0f, 16.0f, 4.0f, color);
		kl_canvas_line(style->canvas, (float)row.x + 13.5f, (float)row.y + 16.0f, (float)row.x + 17.0f, (float)row.y + 19.5f, 2.0f, CAL_COLOR_WHITE);
		kl_canvas_line(style->canvas, (float)row.x + 17.0f, (float)row.y + 19.5f, (float)row.x + 22.5f, (float)row.y + 12.5f, 2.0f, CAL_COLOR_WHITE);
	} else {
		kl_canvas_round_border(style->canvas, (float)row.x + 10.0f, (float)row.y + 8.0f, 16.0f, 16.0f, 4.0f, 1.5f, color);
	}

	/* Its name. */
	(void)kl_text_draw_fit(style->text, style->canvas, row.x + 38, row.y + 21, name, 14U, 0, row.width - 40, style->theme->text);
}

/*
 * Draws an account's heading at y: its address, cut before the mark at the
 * right, and the mark: "!" for something to do in Settings or changes not
 * made (a click says which), "Not found", a faint cloud offline, the
 * arrows while it synchronizes.
 */
static void
view_account_heading(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *region,
	int y,
	size_t index,
	uint64_t now_us)
{
	const struct cal_account *account;
	struct kl_rect mark;
	const char *words;
	unsigned hit;
	size_t length;
	int width;
	int right;
	int room;

	account = &view->accounts[index];
	right = region->x + region->width - 16;
	room = region->width - 32 - CAL_SIDE_MARK;

	/* The mark's place at the right, taking input while it means something to do. */
	mark.x = right - CAL_SIDE_MARK;
	mark.y = y;
	mark.width = CAL_SIDE_MARK;
	mark.height = CAL_SIDE_HEADING;
	if (account->mark == CAL_ACCOUNT_TROUBLE || account->mark == CAL_ACCOUNT_REFUSED) {
		hit = view_side_hit(ui, region, CAL_ID_ACCOUNT, (uint32_t)index, &mark);
		if ((hit & KL_HIT_CLICKED) != 0U && account->mark == CAL_ACCOUNT_TROUBLE)
			view->ask = CAL_ACTION_ACCOUNTS;
		if ((hit & KL_HIT_CLICKED) != 0U && account->mark == CAL_ACCOUNT_REFUSED)
			cal_view_troubles_show(view, account->id, now_us);
		if ((hit & KL_HIT_HOT) != 0U)
			kl_canvas_round(style->canvas, (float)mark.x, (float)mark.y + 3.0f, (float)mark.width, (float)mark.width, 8.0f, style->theme->hover);
		view_centred(style, mark.x + mark.width / 2, y + 21, "!", 14U, 1, style->theme->danger);
	}

	/* The other marks take no input. */
	if (account->mark == CAL_ACCOUNT_SYNCING)
		kl_icon_draw(style->canvas, KL_ICON_REFRESH, (float)mark.x + 5.0f, (float)y + 9.0f, 14.0f, style->theme->text_secondary);
	if (account->mark == CAL_ACCOUNT_OFFLINE)
		view_offline_mark(style->canvas, (float)mark.x + 4.0f, (float)y + 9.0f, style->theme->text_faint);
	if (account->mark == CAL_ACCOUNT_MISSING) {
		words = kl_tr("Not found");
		length = strlen(words);
		width = kl_text_width(style->text, words, length, 10U, 0);
		(void)kl_text_draw(style->text, style->canvas, right - width, y + 20, words, length, 10U, 0, style->theme->text_faint);
		room = right - width - 4 - (region->x + 16);
	}

	/* The address. */
	(void)kl_text_draw_fit(style->text, style->canvas, region->x + 16, y + 20, account->address, 11U, 1, room, style->theme->text_secondary);
}

/* Draws a small cloud, 16 by 12, its left and top at x, y. */
static void
view_offline_mark(
	struct kl_canvas *canvas,
	float x,
	float y,
	kl_color color)
{
	kl_canvas_round(canvas, x, y + 5.0f, 16.0f, 7.0f, 3.5f, color);
	kl_canvas_round(canvas, x + 3.0f, y + 2.0f, 8.0f, 8.0f, 4.0f, color);
	kl_canvas_round(canvas, x + 7.0f, y, 7.0f, 7.0f, 3.5f, color);
}

/* Records the part of a row of the sidebar within its room, for input; a row out of it takes none. */
static unsigned
view_side_hit(
	struct kl_ui *ui,
	const struct kl_rect *region,
	uint32_t id,
	uint32_t index,
	const struct kl_rect *rect)
{
	struct kl_rect seen;
	unsigned hit;
	int bottom;

	/* The part within the room. */
	seen = *rect;
	bottom = seen.y + seen.height;
	if (bottom > region->y + region->height)
		bottom = region->y + region->height;
	if (seen.y < region->y)
		seen.y = region->y;
	seen.height = bottom - seen.y;
	if (seen.height <= 0)
		return 0U;

	hit = kl_ui_hit(ui, id, index, &seen);

	return hit;
}

/* Shows a hidden calendar of this computer again, and leaves that choice for the window to keep. */
static void
view_unhide(
	struct cal_view *view,
	unsigned list)
{
	char key[CAL_KEY_ROOM];

	if ((view->hidden & ((uint64_t)1 << list)) == 0U)
		return;
	view->hidden &= ~((uint64_t)1 << list);
	cal_log("LIST %s shown=1", cal_list_log(list));
	(void)snprintf(key, sizeof(key), "local/%s", cal_list_name(list));
	view_choose(view, key, 1);
}

/* Leaves a choice for the window: the same calendar's replaced; the oldest dropped when there is no room. */
static void
view_choose(
	struct cal_view *view,
	const char *key,
	int shown)
{
	struct cal_choice *choice;
	size_t at;
	int order;

	/* The calendar's choice not taken yet. */
	for (at = 0; at < view->choice_count; at++) {
		order = strcmp(view->choices[at].key, key);
		if (order == 0)
			break;
	}

	/* A new one, the oldest gone when the choices are full. */
	if (at == view->choice_count) {
		if (view->choice_count == CAL_CHOICES_MAX) {
			memmove(&view->choices[0], &view->choices[1], (CAL_CHOICES_MAX - 1U) * sizeof(view->choices[0]));
			at = CAL_CHOICES_MAX - 1U;
		} else {
			view->choice_count++;
		}
	}

	choice = &view->choices[at];
	(void)snprintf(choice->key, sizeof(choice->key), "%s", key);
	choice->shown = shown;
}

/*
 * Draws the bar over the months: back and forward a month and Today at
 * the left, Month / Week / Day in the middle, the search and the menu at
 * the right.
 */
static void
view_topbar(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct kl_rect button;
	struct kl_rect segment;
	enum kl_icon chevron;
	kl_color ink;
	unsigned hits[3];
	unsigned hit;
	int pressed;
	int middle;
	int chosen;
	int i;

	/* Back and forward: a chevron in a soft circle each. */
	middle = area->y + area->height / 2;
	for (i = 0; i < 2; i++) {
		/* The button and its input. */
		button.x = area->x + 16 + i * 38;
		button.y = middle - 16;
		button.width = 32;
		button.height = 32;
		hit = kl_ui_hit(ui, CAL_ID_PREVIOUS + (uint32_t)i, 0U, &button);
		if ((hit & KL_HIT_CLICKED) != 0U)
			cal_view_action(view, CAL_ACTION_PREVIOUS + (unsigned)i, now_us);

		/* Drawn, darker under the pointer. */
		if ((hit & (KL_HIT_HOT | KL_HIT_ACTIVE)) != 0U)
			kl_canvas_circle(style->canvas, (float)button.x + 16.0f, (float)button.y + 16.0f, 16.0f, style->theme->hover);

		/* Its chevron, back or forward. */
		chevron = KL_ICON_FORWARD;
		if (i == 0)
			chevron = KL_ICON_BACK;
		kl_icon_draw(style->canvas, chevron, (float)button.x + 7.0f, (float)button.y + 7.0f, 18.0f, style->theme->icon);
	}

	/* Today. */
	button.x = area->x + 16 + 80;
	button.y = middle - 16;
	button.width = kl_button_width(style, kl_tr("Today"));
	if (button.width < 72)
		button.width = 72;
	button.height = 32;
	pressed = kl_button(ui, style, CAL_ID_TODAY, &button, kl_tr("Today"), 0U);
	if (pressed)
		cal_view_action(view, CAL_ACTION_TODAY, now_us);

	/* Month / Week / Day in the middle. */
	segment.width = 3 * 62 + 6;
	segment.height = 32;
	segment.x = area->x + (area->width - segment.width) / 2;
	segment.y = middle - 16;
	kl_canvas_round(style->canvas, (float)segment.x, (float)segment.y, (float)segment.width, (float)segment.height, 10.0f, KL_RGBA(0x8a96aa, 30));
	for (i = 0; i < 3; i++) {
		/* One segment's input first, so that a click shows its view in this frame. */
		button.x = segment.x + 3 + i * 62;
		button.y = segment.y + 3;
		button.width = 62;
		button.height = 26;
		hits[i] = kl_ui_hit(ui, CAL_ID_SEGMENT, (uint32_t)i, &button);
		if ((hits[i] & KL_HIT_CLICKED) != 0U) {
			view->mode = i;
			cal_log("MODE %s", view_segments[i]);
		}
	}

	/* Then each drawn. */
	for (i = 0; i < 3; i++) {
		/* One segment. */
		button.x = segment.x + 3 + i * 62;
		button.y = segment.y + 3;
		button.width = 62;
		button.height = 26;
		hit = hits[i];

		/* The one chosen in the accent and bold, the others plain. */
		ink = style->theme->text;
		chosen = 0;
		if (i == view->mode) {
			kl_canvas_round(style->canvas, (float)button.x, (float)button.y, (float)button.width, (float)button.height, 8.0f, style->theme->accent);
			ink = style->theme->accent_ink;
			chosen = 1;
		} else if ((hit & KL_HIT_HOT) != 0U) {
			kl_canvas_round(style->canvas, (float)button.x, (float)button.y, (float)button.width, (float)button.height, 8.0f, style->theme->hover);
		}

		/* Its name. */
		view_centred_fit(style, button.x + button.width / 2, button.y + 18, kl_tr(view_segments[i]), 13U, chosen, button.width - 4, ink);
	}

	/* The menu at the right, and the search before it. */
	button.x = area->x + area->width - 16 - 32;
	button.y = middle - 16;
	button.width = 32;
	button.height = 32;
	hit = kl_ui_hit(ui, CAL_ID_MORE, 0U, &button);
	if ((hit & KL_HIT_CLICKED) != 0U)
		cal_view_notice(view, kl_tr("The menu is not in this version yet."), now_us);

	/* The menu's three dots, on a soft circle under the pointer. */
	if ((hit & KL_HIT_HOT) != 0U)
		kl_canvas_circle(style->canvas, (float)button.x + 16.0f, (float)button.y + 16.0f, 16.0f, style->theme->hover);
	for (i = 0; i < 3; i++)
		kl_canvas_circle(style->canvas, (float)button.x + 9.0f + 7.0f * (float)i, (float)button.y + 16.0f, 1.8f, style->theme->icon);
}

/*
 * Draws the days of the week over the months' columns, Sunday in red and
 * Saturday in blue.
 */
static void
view_weekdays(
	const struct kl_style *style,
	const struct kl_rect *area)
{
	kl_color ink;
	int column;
	int i;

	/* Each day's name in the middle of its column. */
	column = (area->width - 2 * CAL_GRID_PAD) / 7;
	for (i = 0; i < 7; i++) {
		/* Its color. */
		ink = style->theme->text_secondary;
		if (i == 0)
			ink = CAL_COLOR_SUNDAY_TEXT;
		else if (i == 6)
			ink = CAL_COLOR_SATURDAY_TEXT;
		view_centred(style, area->x + CAL_GRID_PAD + column * i + column / 2, area->y + 20, cal_weekday_short(i), 12U, 1, ink);
	}
}

/* Draws a month's heading: its name bold and its year lighter, in the order the language takes. */
static void
view_month_heading(
	const struct kl_style *style,
	int x,
	int y,
	const struct cal_date *first)
{
	const char *month;
	const char *order;
	char number[24];
	char year[32];
	int year_first;
	int width;

	(void)snprintf(number, sizeof(number), "%d", first->year);
	(void)kl_tr_format(year, sizeof(year), kl_trc("year", "{1}"), number, NULL);
	month = cal_month_label(first->month);
	order = kl_trc("month heading", "{1} {2}");
	year_first = strncmp(order, "{2}", 3U);

	/* One after the other, a space between them. */
	if (year_first == 0) {
		width = kl_text_width(style->text, year, strlen(year), 22U, 0);
		cal_label_draw(style, x, y, year, 22U, 0, style->theme->text_faint);
		cal_label_draw(style, x + width + 8, y, month, 22U, 1, style->theme->text);
	} else {
		width = kl_text_width(style->text, month, strlen(month), 22U, 1);
		cal_label_draw(style, x, y, month, 22U, 1, style->theme->text);
		cal_label_draw(style, x + width + 8, y, year, 22U, 0, style->theme->text_faint);
	}
}

/*
 * Draws the months one under another in their band, scrolled: each its
 * heading and its weeks of cells.
 */
static void
view_grid(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct cal_date first;
	struct cal_date date;
	struct kl_rect cell;
	struct kl_rect line;
	int cell_height;
	int column;
	int content;
	int top;
	int rows;
	int lead;
	int length;
	int inside;
	int month;
	int row;
	int i;

	/* The cells' size, and the months' height. */
	cell_height = view_cell_height(area, view->range_note[0] != '\0');
	column = (area->width - 2 * CAL_GRID_PAD) / 7;
	content = view_month_top(view, CAL_MONTHS, cell_height) + CAL_GRID_PAD;
	kl_scroll_set_size(&view->scroll, (double)area->width, (double)content, (double)area->width, (double)area->height);

	/* A month to go to (counted from 1): its heading at the top. */
	if (view->scroll_to > 0) {
		top = view_month_top(view, view->scroll_to - 1, cell_height);
		kl_scroll_move_to(&view->scroll, 0.0, (double)top, view->scroll_glide && !view->reduce_motion, now_us);
		view->scroll_to = 0;
	}

	/* The viewport takes the wheel and a finger's drag; its cells are found again. */
	kl_ui_scroll_region(ui, CAL_ID_GRID, area, &view->scroll);
	kl_canvas_clip_push(style->canvas, area);
	view->cell_count = 0;

	/* Each month whose block shows. */
	for (month = 0; month < CAL_MONTHS; month++) {
		/* Where it is, and whether it shows. */
		top = area->y + view_month_top(view, month, cell_height) - (int)view->scroll.y;
		rows = view_month_rows(view, month, &first);
		if (top > area->y + area->height || top + CAL_HEADING + rows * cell_height < area->y)
			continue;

		/* Its heading: the month bold, the year lighter. */
		view_month_heading(style, area->x + CAL_GRID_PAD + 4, top + 36, &first);

		/* Its weeks: the first starts on the Sunday before the 1st. */
		lead = cal_weekday(&first);
		length = cal_days_in_month(first.year, first.month);
		for (row = 0; row < rows; row++) {
			for (i = 0; i < 7; i++) {
				/* The cell and its day (a day of the month before or after is grey). */
				cell.x = area->x + CAL_GRID_PAD + column * i;
				cell.y = top + CAL_HEADING + row * cell_height;
				cell.width = column;
				cell.height = cell_height;
				date = first;
				cal_add_days(&date, row * 7 + i - lead);
				inside = 0;
				if (row * 7 + i - lead >= 0 && row * 7 + i - lead < length)
					inside = 1;

				/* A cell out of the band is not drawn. */
				if (cell.y > area->y + area->height || cell.y + cell.height < area->y)
					continue;

				/* The cell. */
				view_cell(view, ui, style, &cell, area, &date, inside, now_us);
			}
		}

		/* The lines between the weeks and the edge of the month. */
		for (row = 0; row <= rows; row++) {
			line.x = area->x + CAL_GRID_PAD;
			line.y = top + CAL_HEADING + row * cell_height;
			line.width = column * 7;
			line.height = 1;
			kl_canvas_fill(style->canvas, &line, style->theme->row_separator);
		}
	}

	/* The clip goes, and the bar shows while the months move. */
	kl_canvas_clip_pop(style->canvas);
	(void)kl_scroll_draw_bars(&view->scroll, style->canvas, area, style->theme, now_us);
}

/*
 * Draws one cell: its ground (Sunday's and Saturday's, today's, sinking
 * after a drop), its number, its events as pills, the ring of the day
 * chosen or of a drop's target; a day of the month takes clicks (a
 * double click or tap on a pill opens its item in the editor), and a grey
 * day of another month takes a drop alone.
 */
static void
view_cell(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *cell,
	const struct kl_rect *band,
	const struct cal_date *date,
	int inside,
	uint64_t now_us)
{
	struct view_entry entries[CAL_DAY_EVENTS];
	struct kl_rect ground;
	struct kl_rect seen;
	char number[24];
	char more[32];
	kl_color ink;
	kl_color color;
	kl_color tint;
	struct view_entry clicked;
	int under;
	int sinking;
	int chosen;
	int shown;
	float depth;
	unsigned hit;
	size_t count;
	size_t fits;
	size_t i;
	int weekday;
	int today;
	int room;
	int y;

	/* The weekend's grounds. */
	weekday = cal_weekday(date);
	ground = *cell;
	if (weekday == 0)
		kl_canvas_fill(style->canvas, &ground, CAL_COLOR_SUNDAY);
	else if (weekday == 6)
		kl_canvas_fill(style->canvas, &ground, CAL_COLOR_SATURDAY);

	/* The part of it within the months' band, which alone takes input. */
	seen = *cell;
	if (seen.y < band->y) {
		seen.height -= band->y - seen.y;
		seen.y = band->y;
	}

	/* Cut at the band's bottom too. */
	if (seen.y + seen.height > band->y + band->height)
		seen.height = band->y + band->height - seen.y;

	/* Where a drop finds it. */
	if (view->cell_count < CAL_CELLS_MAX && seen.height > 0) {
		view->cells[view->cell_count].rect = seen;
		view->cells[view->cell_count].date = *date;
		view->cells[view->cell_count].inside = inside;
		view->cell_count++;
	}

	/* A day of the month before or after: its number, grey, and a drag's target. */
	(void)snprintf(number, sizeof(number), "%d", date->day);
	if (!inside) {
		(void)kl_text_draw(style->text, style->canvas, cell->x + 10, cell->y + 21, number, strlen(number), 13U, 0, style->theme->text_faint);
		view_target_mark(view, ui, style, cell);
		return;
	}

	/* Its input. */
	hit = 0;
	if (seen.height > 0)
		hit = kl_ui_hit(ui, CAL_ID_CELL, (uint32_t)(date->year * 10000 + date->month * 100 + date->day), &seen);
	if ((hit & KL_HIT_CLICKED) != 0U) {
		kl_ui_clear_focus(ui);
		cal_view_select(view, date, now_us);
	}

	/* What of the cell a click or tap was on. */
	under = VIEW_PILL_NONE;
	memset(&clicked, 0, sizeof(clicked));
	if ((hit & KL_HIT_CLICKED) != 0U)
		under = view_pill_at(view, ui, cell, date, &clicked);

	/*
	 * A double click or tap on one of its pills opens that item in the
	 * editor (its first click only chose the day); one click or tap where
	 * there is no item opens a new event of the day -- the second of a
	 * double click there leaves the new event as the first opened it.
	 */
	if ((hit & KL_HIT_DOUBLE) != 0U) {
		if (under == VIEW_PILL_ITEM) {
			view_open(view, &clicked, date, now_us);
		}
	} else if (under == VIEW_PILL_NONE && (hit & KL_HIT_CLICKED) != 0U) {
		view_blank(view, date, now_us);
	}

	/* Today's cell, logged when it moves (the tests drop on it). */
	today = cal_same_day(date, &view->today);
	if (today && seen.height > 0 && (seen.x != view->today_x || seen.y != view->today_y)) {
		view->today_x = seen.x;
		view->today_y = seen.y;
		cal_log("CELL today x=%d y=%d width=%d height=%d", seen.x, seen.y, seen.width, seen.height);
	}

	/*
	 * A cell outside the part of the frame being drawn shows nothing of
	 * what follows, which is drawn within the cell: its events are not
	 * looked up nor its words set (ws210-p014: a frame of the lit row of
	 * the sidebar spent half its time on the months' cells, the Pi 4).
	 */
	shown = view_in_clip(style->canvas, cell);
	if (!shown)
		return;

	/* Sinking after a drop: pressed in a little, and shaded, for a moment. */
	sinking = 0;
	if (view->sinking)
		sinking = cal_same_day(date, &view->sink_date);
	if (sinking) {
		depth = sinf(CAL_PI * (float)(now_us - view->sink_us) / (float)CAL_SINK_US);
		ground.x += (int)(3.0f * depth);
		ground.y += (int)(3.0f * depth);
		ground.width -= (int)(6.0f * depth);
		ground.height -= (int)(6.0f * depth);
		kl_canvas_round(style->canvas, (float)ground.x, (float)ground.y, (float)ground.width, (float)ground.height, 8.0f, KL_RGBA(style->theme->accent, (unsigned)(60.0f * depth)));
	}

	/* The number's color: red on a Sunday, blue on a Saturday. */
	ink = style->theme->text;
	if (weekday == 0)
		ink = CAL_COLOR_SUNDAY_TEXT;
	else if (weekday == 6)
		ink = CAL_COLOR_SATURDAY_TEXT;

	/* Today: the cell in the accent's tint, its number white in an accent circle. */
	today = cal_same_day(date, &view->today);
	if (today) {
		kl_canvas_round(style->canvas, (float)ground.x + 2.0f, (float)ground.y + 2.0f, (float)ground.width - 4.0f, (float)ground.height - 4.0f, 8.0f, KL_RGBA(style->theme->accent, 30));
		kl_canvas_circle(style->canvas, (float)cell->x + 17.0f, (float)ground.y + 16.0f, 12.0f, style->theme->accent);
		ink = style->theme->accent_ink;
	}

	/* The number. */
	if (today) {
		view_centred(style, cell->x + 17, ground.y + 21, number, 13U, 1, ink);
	} else {
		(void)kl_text_draw(style->text, style->canvas, cell->x + 10, ground.y + 21, number, strlen(number), 13U, 0, ink);
	}

	/* The events as pills, as many as fit; "+N more" for the rest. */
	count = view_day(view, date, entries, CAL_DAY_EVENTS);
	fits = (size_t)((cell->height - 34) / (CAL_PILL + CAL_PILL_GAP));
	if (count > fits && fits > 0U)
		fits--;
	y = ground.y + 30;
	for (i = 0; i < count && i < fits; i++) {
		/* A memo: an outlined pill with its note, apart from the events. */
		if (entries[i].memo != NULL) {
			kl_canvas_round(style->canvas, (float)cell->x + 5.0f, (float)y, (float)cell->width - 10.0f, (float)CAL_PILL, 6.0f, kl_theme_choose(KL_RGBA(0xffffff, 200), KL_RGBA(0x2a2f38, 200)));
			kl_canvas_round_border(style->canvas, (float)cell->x + 5.0f, (float)y, (float)cell->width - 10.0f, (float)CAL_PILL, 6.0f, 1.0f, CAL_COLOR_MEMO_EDGE);
			view_note_icon(style->canvas, (float)cell->x + 8.0f, (float)y + 3.0f, 12.0f);
			(void)kl_text_draw_fit(style->text, style->canvas, cell->x + 24, y + 13, entries[i].title, 11U, 0, cell->width - 33, style->theme->text);
			y += CAL_PILL + CAL_PILL_GAP;
			continue;
		}

		/* Its colors: its calendar's tint and the text's. */
		color = entries[i].color;
		tint = (color & 0xffffffU) | 0x30000000U;
		ink = style->theme->text;

		/* The pill (only its edge for an invitation not answered), a dot of its color, its mark, the title. */
		if ((entries[i].marks & CAL_TURN_ASKED) != 0U)
			kl_canvas_round_border(style->canvas, (float)cell->x + 5.0f, (float)y, (float)cell->width - 10.0f, (float)CAL_PILL, 6.0f, 1.0f, color);
		else
			kl_canvas_round(style->canvas, (float)cell->x + 5.0f, (float)y, (float)cell->width - 10.0f, (float)CAL_PILL, 6.0f, tint);
		kl_canvas_circle(style->canvas, (float)cell->x + 12.0f, (float)y + 9.0f, 3.0f, color);
		room = view_marks(style, &entries[i], cell->x + cell->width - 9, y + 9);
		(void)kl_text_draw_fit(style->text, style->canvas, cell->x + 19, y + 13, entries[i].title, 11U, 0, cell->width - 28 - room, ink);
		y += CAL_PILL + CAL_PILL_GAP;
	}

	/* The rest, counted. */
	if (count > i) {
		(void)snprintf(number, sizeof(number), "%zu", count - i);
		(void)kl_tr_format(more, sizeof(more), kl_tr("+{1} more"), number, NULL);
		(void)kl_text_draw(style->text, style->canvas, cell->x + 10, y + 12, more, strlen(more), 11U, 0, style->theme->text_secondary);
	}

	/* The day chosen: a ring of the accent. */
	chosen = cal_same_day(date, &view->selected);
	if (chosen)
		kl_canvas_round_border(style->canvas, (float)ground.x + 2.0f, (float)ground.y + 2.0f, (float)ground.width - 4.0f, (float)ground.height - 4.0f, 8.0f, 2.0f, style->theme->accent);

	/* The target of a drag: a ring and a tint. */
	view_target_mark(view, ui, style, cell);
}

/* Draws the ring and tint of a drag's target over a part when the point of the drag is in it. */
static void
view_target_mark(
	const struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *rect)
{
	double px;
	double py;

	/* A text over the window, or a kind or memo dragged that has moved. */
	if (view->text_over) {
		/* A part under the editor's card takes no text. */
		px = view->text_x;
		py = view->text_y;
		if (view_under_card(view, px, py))
			return;
	} else if (view->dragging < 0 || !view->drag_moved) {
		return;
	} else if (view->touch_drag) {
		px = view->drag_x;
		py = view->drag_y;
	} else {
		kl_ui_pointer(ui, &px, &py);
	}

	/* Another part. */
	if (px < rect->x || px >= rect->x + rect->width)
		return;
	if (py < rect->y || py >= rect->y + rect->height)
		return;

	/* The tint and the ring. */
	kl_canvas_round(style->canvas, (float)rect->x + 2.0f, (float)rect->y + 2.0f, (float)rect->width - 4.0f, (float)rect->height - 4.0f, 8.0f, KL_RGBA(style->theme->accent, 24));
	kl_canvas_round_border(style->canvas, (float)rect->x + 2.0f, (float)rect->y + 2.0f, (float)rect->width - 4.0f, (float)rect->height - 4.0f, 8.0f, 2.0f, KL_RGBA(style->theme->accent, 160));
}

/*
 * Tells what of a cell is under the point of the input: an item's pill
 * (its index in the store in *index), "+N more", or neither (the pills
 * are laid out as view_cell draws them, a cell that is not sinking).
 */
static int
view_pill_at(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_rect *cell,
	const struct cal_date *date,
	struct view_entry *found)
{
	struct view_entry entries[CAL_DAY_EVENTS];
	size_t count;
	size_t fits;
	size_t i;
	double px;
	double py;
	int y;

	/* The items, as many pills as fit. */
	count = view_day(view, date, entries, CAL_DAY_EVENTS);
	fits = (size_t)((cell->height - 34) / (CAL_PILL + CAL_PILL_GAP));
	if (count > fits && fits > 0U)
		fits--;

	/* Beside the pills: none of them. */
	kl_ui_pointer(ui, &px, &py);
	if (px < (double)(cell->x + 5) || px >= (double)(cell->x + cell->width - 5))
		return VIEW_PILL_NONE;

	/* The pill under the point. */
	y = cell->y + 30;
	for (i = 0; i < count && i < fits; i++) {
		if (py >= (double)y && py < (double)(y + CAL_PILL)) {
			*found = entries[i];
			return VIEW_PILL_ITEM;
		}

		/* The next pill under it. */
		y += CAL_PILL + CAL_PILL_GAP;
	}

	/* "+N more" under the last pill, for the items that did not fit. */
	if (count > i &&
	    py >= (double)y &&
	    py < (double)(y + CAL_PILL))
		return VIEW_PILL_MORE;

	/* Neither: the cell's ground or its number. */
	return VIEW_PILL_NONE;
}

/* Tells whether a rectangle (in the canvas's units) has a pixel within its clip (the part of the frame being drawn, in pixels). */
static int
view_in_clip(
	const struct kl_canvas *canvas,
	const struct kl_rect *rect)
{
	struct kl_rect clip;

	/* The clip in units, as the rectangle is. */
	kl_canvas_logical(canvas, &canvas->clip, &clip);

	/* Left or right of the clip. */
	if (rect->x + rect->width <= clip.x || rect->x >= clip.x + clip.width)
		return 0;

	/* Above or below it. */
	if (rect->y + rect->height <= clip.y || rect->y >= clip.y + clip.height)
		return 0;

	/* Some of it is within. */
	return 1;
}

/*
 * Draws the panel to add an event: its title and what to do, a card for
 * each kind (dragged onto a date, it adds an event), Custom, and the desk
 * calendar in 3D with its words.
 */
static void
view_panel(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct kl_rect day;
	struct kl_rect editor;
	struct kl_rect rest;
	int memo_height;
	int bottom;
	int band;
	int shown;
	int top;

	/* An event being edited: the editor in the whole panel. */
	if (view->editing) {
		editor.x = area->x + 14;
		editor.y = area->y + 14;
		editor.width = area->width - 28;
		editor.height = area->height - 28;
		editor_draw(view, ui, style, &editor, now_us);
		memset(&view->day_card, 0, sizeof(view->day_card));
		return;
	}

	/* The page of changes that could not be made takes it too. */
	shown = cal_sheet_shown(view, now_us);
	if (shown) {
		editor.x = area->x + 14;
		editor.y = area->y + 14;
		editor.width = area->width - 28;
		editor.height = area->height - 28;
		cal_sheet_draw(view, ui, style, &editor, now_us);
		memset(&view->day_card, 0, sizeof(view->day_card));
		return;
	}

	/* Otherwise the band of those changes, and under it the kinds of event to drag. */
	band = cal_sheet_band(view, ui, style, area);
	rest = *area;
	rest.y += band;
	rest.height -= band;
	area = &rest;
	bottom = view_kind_cards(view, ui, style, area, now_us);

	/*
	 * The memo below, as tall as it may be while the day chosen keeps the
	 * room it needs under it (a short window makes the memo shorter, down
	 * to a few lines), then the day chosen while there is room.
	 */
	top = bottom + 14;
	memo_height = area->y + area->height - 14 - CAL_DAY_MIN - 12 - (top + CAL_MEMO_HEADER + 4);
	if (memo_height > CAL_MEMO_HEIGHT)
		memo_height = CAL_MEMO_HEIGHT;
	else if (memo_height < CAL_MEMO_LEAST)
		memo_height = CAL_MEMO_LEAST;
	top = view_memo(view, ui, style, area, top, memo_height, now_us);
	day.x = area->x + 14;
	day.y = top + 12;
	day.width = area->width - 28;
	day.height = area->y + area->height - 14 - day.y;
	if (day.height >= CAL_DAY_DESK_HEIGHT + 8) {
		view->day_card = day;
		view_chosen_day(view, ui, style, &day, now_us);
	}
}

/* Draws the title, the kinds of event to drag onto a date and Custom; returns the bottom of what it drew. */
static int
view_kind_cards(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct kl_rect card;
	const char *line;
	kl_color ground;
	unsigned hit;
	size_t length;
	int card_width;
	int top;
	int i;

	/* The title and what to do. */
	cal_label_draw(style, area->x + 18, area->y + 36, kl_tr("Add Event"), 18U, 1, style->theme->text);
	line = kl_tr("Drag an icon to a date on the calendar to create a new event.");
	length = kl_text_break(style->text, line, 12U, 0, area->width - 36);
	(void)kl_text_draw(style->text, style->canvas, area->x + 18, area->y + 58, line, length, 12U, 0, style->theme->text_secondary);
	(void)kl_text_draw_fit(style->text, style->canvas, area->x + 18, area->y + 75, line + length, 12U, 0, area->width - 36, style->theme->text_secondary);

	/* The kinds' cards, two by two. */
	card_width = (area->width - 2 * 14 - 8) / 2;
	top = area->y + 92;
	for (i = 0; i < SC_ICONS; i++) {
		/* The card and its input: a press held and moved is a drag. */
		card.x = area->x + 14 + (i % 2) * (card_width + 8);
		card.y = top + (i / 2) * (CAL_KIND_HEIGHT + 8);
		card.width = card_width;
		card.height = CAL_KIND_HEIGHT;
		hit = view_drag_source(view, ui, CAL_ID_KIND, i, &card, now_us);

		/* Drawn: white (a lighter veil on glass), tinted under the pointer, its icon, its kind and what it holds. */
		ground = CAL_COLOR_SURFACE;
		if (view->glass)
			ground = CAL_COLOR_KIND_GLASS;
		kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, ground);
		if ((hit & (KL_HIT_HOT | KL_HIT_ACTIVE)) != 0U)
			kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, KL_RGBA(style->theme->accent, 16));
		kl_canvas_round_border(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, 1.0f, style->theme->panel_edge);
		kl_canvas_image(style->canvas, &view->icons[i], (float)(card.x + (card.width - CAL_ICON) / 2), (float)card.y + 6.0f, (float)CAL_ICON, (float)CAL_ICON, 0.0f, 1.0f);
		view_centred_fit(style, card.x + card.width / 2, card.y + 78, kl_tr(view_kinds[i]), 13U, 1, card.width - 8, style->theme->text);
		view_centred_fit(style, card.x + card.width / 2, card.y + 96, kl_tr(view_kind_lines[i]), 10U, 0, card.width - 8, style->theme->text_secondary);
	}

	/* Custom: not in the mock. */
	card.x = area->x + 14;
	card.y = top + 2 * (CAL_KIND_HEIGHT + 8);
	card.width = area->width - 28;
	card.height = 52;
	hit = kl_ui_hit(ui, CAL_ID_CUSTOM, 0U, &card);
	if ((hit & KL_HIT_CLICKED) != 0U)
		cal_view_notice(view, kl_tr("Custom kinds are not in this version yet."), now_us);
	ground = CAL_COLOR_SURFACE;
	if (view->glass)
		ground = CAL_COLOR_KIND_GLASS;
	kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, ground);
	if ((hit & KL_HIT_HOT) != 0U)
		kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, KL_RGBA(style->theme->accent, 16));
	kl_canvas_round_border(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, 1.0f, style->theme->panel_edge);
	kl_canvas_circle(style->canvas, (float)card.x + 28.0f, (float)card.y + 26.0f, 16.0f, KL_RGBA(style->theme->accent, 30));
	kl_icon_draw(style->canvas, KL_ICON_PLUS, (float)card.x + 19.0f, (float)card.y + 17.0f, 18.0f, style->theme->accent);
	(void)kl_text_draw_fit(style->text, style->canvas, card.x + 54, card.y + 23, kl_tr("Custom"), 13U, 1, card.width - 58, style->theme->text);
	(void)kl_text_draw_fit(style->text, style->canvas, card.x + 54, card.y + 40, kl_tr("Create your own"), 11U, 0, card.width - 58, style->theme->text_secondary);

	/* Succeeded: the bottom of the Custom card. */
	return card.y + card.height;
}

/*
 * Draws the small desk calendar of the day chosen in 3D in an area: still,
 * its page turning over when the day changes, a soft shadow under.
 */
static void
view_desk(
	struct cal_view *view,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct r3_texture textures[SC_TEXTURES];
	struct r3_matrix turn;
	struct r3_matrix tilt;
	struct r3_matrix place;
	struct cal_date next;
	float flip;
	float opacity;
	float progress;
	struct kl_rect clip;
	int seen;
	int drew_page;
	int drew_next;
	int error;
	int still;
	int whole;
	int same;
	int i;

	/*
	 * A frame drawn only in a part away from the desk calendar (a lit
	 * widget, BUG-226) leaves it as it is: its 3D picture is not made
	 * again, which was most of a hover's frame (2026-10-12, the Pi 4).
	 * What was kept under it stays kept, as nothing was drawn there
	 * (ws210-p014), when it was kept for this area.
	 */
	view->desk_seen = 1;
	same = 0;
	if (view->desk_area.x == area->x &&
	    view->desk_area.y == area->y &&
	    view->desk_area.width == area->width &&
	    view->desk_area.height == area->height)
		same = 1;
	if (!same)
		view->desk_valid = 0;
	seen = view_in_clip(style->canvas, area);
	if (!seen)
		return;

	/*
	 * Drawn again: what is under it is kept again below, but only when the
	 * frame draws all of its area; one drawn in a part that cuts it keeps
	 * nothing (the rest of the area still holds the last frame's desk
	 * calendar), and the next frame of the desk alone draws the whole view.
	 */
	view->desk_valid = 0;
	whole = 0;
	kl_canvas_logical(style->canvas, &style->canvas->clip, &clip);
	if (area->x >= clip.x &&
	    area->y >= clip.y &&
	    area->x + area->width <= clip.x + clip.width &&
	    area->y + area->height <= clip.y + clip.height)
		whole = 1;

	/* The target and the picture at the area's size (made again when it changes). */
	if (view->picture.width != area->width || view->picture.height != area->height) {
		kl_image_release(&view->picture);
		r3_target_release(&view->target);
		error = kl_image_create(&view->picture, area->width, area->height);
		if (error != 0)
			return;
		error = r3_target_init(&view->target, area->width * CAL_SUPERSAMPLE, area->height * CAL_SUPERSAMPLE);
		if (error != 0) {
			kl_image_release(&view->picture);
			return;
		}
		view->picture_still = 0;
	}

	/* The pages' pictures: the day shown, and under it the day it turns to. */
	next = view->shown;
	if (view->flipping)
		next = view->flip_to;
	drew_page = view_page(view, style, SC_TEXTURE_PAGE, &view->shown);
	drew_next = view_page(view, style, SC_TEXTURE_NEXT, &next);

	/*
	 * Still, with the pages the picture was made of: the picture as it is
	 * (ws210-p014, 2026-10-12: the desk calendar made again in 3D for each
	 * frame was a quarter of a whole frame's time on the Pi 4).  A page
	 * that starts to turn in this frame has not moved yet and hides the
	 * page under it, so the still picture is its first frame too (the
	 * frame of the click that chose the day).
	 */
	still = 0;
	if (view->picture_still && !drew_page) {
		if (!view->flipping && !drew_next)
			still = 1;
		else if (view->flipping && now_us <= view->flip_us)
			still = 1;
	}

	/* Otherwise the desk calendar made in 3D into the picture. */
	if (!still) {
		/* The pages as its textures. */
		for (i = 0; i < SC_TEXTURES; i++) {
			textures[i].pixels = view->pages[i].pixels;
			textures[i].width = view->pages[i].width;
			textures[i].height = view->pages[i].height;
			textures[i].stride = view->pages[i].stride;
		}

		/* The page turning: over the top, eased, fading out from a third of the way. */
		flip = 0.0f;
		opacity = 1.0f;
		if (view->flipping) {
			progress = (float)(now_us - view->flip_us) / (float)CAL_FLIP_US;
			flip = 0.85f * CAL_PI * view_ease(progress);
			if (progress > 0.3f)
				opacity = 1.0f - view_ease((progress - 0.3f) / 0.6f);
		}

		/* The camera: the desk calendar a little turned and tilted, before it. */
		view->target.focal = (float)view->target.height * 2.3f;
		view->target.cx = (float)view->target.width * 0.5f;
		view->target.cy = (float)view->target.height * 0.5f;
		r3_rotate_y(&turn, -0.3f);
		r3_rotate_x(&tilt, 0.18f);
		r3_translate(&place, 0.0f, 0.0f, CAL_DESK_DISTANCE);
		r3_combine(&tilt, &turn, &turn);
		r3_combine(&place, &turn, &turn);

		/* The desk calendar, into the picture; a still one is kept. */
		r3_target_clear(&view->target);
		sc_mesh_clear(view->mesh);
		sc_desk_calendar(view->mesh, flip, opacity);
		sc_draw(&view->target, view->mesh, &turn, textures);
		r3_resolve(&view->target, CAL_SUPERSAMPLE, &view->picture);
		view->picture_still = 0;
		if (!view->flipping)
			view->picture_still = 1;
	}

	/* What is under it, kept for the frames of the desk alone (when the frame draws all of it), and the shadow on the desk. */
	if (whole)
		view_keep_under(view, style, area);
	kl_canvas_shadow(style->canvas, (float)area->x + (float)area->width * 0.2f, (float)area->y + (float)area->height * 0.8f, (float)area->width * 0.6f, 5.0f, 3.0f, 6.0f, KL_RGBA(0x1f3a66, 40));

	/* The picture over it. */
	kl_canvas_image(style->canvas, &view->picture, (float)area->x, (float)area->y, (float)area->width, (float)area->height, 0.0f, 1.0f);
}

/*
 * Keeps what is on the canvas under the desk calendar's area, for the
 * frames of the desk alone; the area must lie within the canvas.
 */
static void
view_keep_under(
	struct cal_view *view,
	const struct kl_style *style,
	const struct kl_rect *area)
{
	const uint32_t *line;
	size_t row;
	int error;

	/* Desk-only shortcut uses pixel-exact copy at 100 % scale. */
	if (style->canvas->scale != 0U && style->canvas->scale != KL_SCALE_BASE) {
		view->desk_valid = 0;
		return;
	}

	/* Within the canvas, or not kept. */
	if (area->x < 0 ||
	    area->y < 0 ||
	    area->x + area->width > style->canvas->width ||
	    area->y + area->height > style->canvas->height)
		return;

	/* A picture of the area's size (made again when it changes). */
	if (view->under.width != area->width || view->under.height != area->height) {
		kl_image_release(&view->under);
		error = kl_image_create(&view->under, area->width, area->height);
		if (error != 0)
			return;
	}

	/* The canvas's rows under it. */
	for (row = 0; row < (size_t)area->height; row++) {
		line = style->canvas->pixels + ((size_t)area->y + row) * style->canvas->stride + (size_t)area->x;
		memcpy(view->under.pixels + row * view->under.stride, line, (size_t)area->width * sizeof(line[0]));
	}

	/* Kept: a frame of the desk alone may follow. */
	view->desk_area = *area;
	view->desk_valid = 1;
}

/*
 * Draws a page's picture for a day, unless it shows that day already: a
 * band with the month (red on a Sunday), the day's number large, and the
 * day of the week.  Returns 1 when it drew the page, 0 when not.
 */
static int
view_page(
	struct cal_view *view,
	const struct kl_style *style,
	int index,
	const struct cal_date *date)
{
	struct kl_style page_style;
	struct kl_canvas canvas;
	struct kl_image *image;
	struct kl_rect rect;
	char text[32];
	kl_color band;
	kl_color band_ink;
	kl_color ink;
	int weekday;
	int error;
	int same;
	size_t i;
	char number[24];

	/* The picture, made once. */
	image = &view->pages[index];
	if (image->pixels == NULL) {
		error = kl_image_create(image, CAL_PAGE_WIDTH, CAL_PAGE_HEIGHT);
		if (error != 0)
			return 0;
		view->page_dates[index].year = 0;
	}

	/* Showing the day already, in the accent the user chose now (ws179-p002). */
	same = cal_same_day(&view->page_dates[index], date);
	if (same && view->page_accents[index] == style->theme->accent)
		return 0;

	/* A canvas on it. */
	error = kl_canvas_init(&canvas, image->pixels, image->stride, image->width, image->height);
	if (error != 0)
		return 0;

	/* The colors: the band in the accent the user chose with its ink (red with white on a Sunday), the number red on a Sunday and blue on a Saturday. */
	weekday = cal_weekday(date);
	band = style->theme->accent;
	band_ink = style->theme->accent_ink;
	ink = CAL_COLOR_PAPER_TEXT;
	if (weekday == 0) {
		band = KL_RGB(0xe5484d);
		band_ink = CAL_COLOR_WHITE;
		ink = CAL_COLOR_SUNDAY_TEXT;
	} else if (weekday == 6) {
		ink = CAL_COLOR_SATURDAY_TEXT;
	}

	/* The paper, and the band at its top. */
	rect.x = 0;
	rect.y = 0;
	rect.width = image->width;
	rect.height = image->height;
	kl_canvas_fill(&canvas, &rect, CAL_COLOR_WHITE);
	rect.height = 64;
	kl_canvas_fill(&canvas, &rect, band);

	/* The month in capitals and the year on the band. */
	(void)snprintf(number, sizeof(number), "%d", date->year);
	(void)kl_tr_format(text, sizeof(text), kl_trc("month of a year", "{1} {2}"), cal_month_label(date->month), number, NULL);
	for (i = 0; text[i] != '\0'; i++) {
		/* One letter in capitals. */
		if (text[i] >= 'a' && text[i] <= 'z')
			text[i] = (char)(text[i] - 'a' + 'A');
	}

	/* The words, centred, through a style on the page's canvas. */
	page_style = *style;
	page_style.canvas = &canvas;
	view_centred(&page_style, image->width / 2, 42, text, 20U, 1, band_ink);
	(void)snprintf(text, sizeof(text), "%d", date->day);
	view_centred(&page_style, image->width / 2, 196, text, 118U, 1, ink);
	view_centred(&page_style, image->width / 2, 240, cal_weekday_label(weekday), 22U, 0, CAL_COLOR_PAPER_SOFT);

	/* The page's lower edge, a faint line. */
	rect.y = image->height - 2;
	rect.height = 2;
	kl_canvas_fill(&canvas, &rect, KL_RGB(0xe3e8f0));

	/* Done: it shows the day. */
	kl_canvas_release(&canvas);
	view->page_dates[index] = *date;
	view->page_accents[index] = style->theme->accent;
	return 1;
}

/*
 * Carries out the end of a press on a kind's card at a point: a drag let
 * go on a day adds an event there, a press that did not move says what to
 * do, a drag let go elsewhere does nothing.
 */
static void
view_let_go(
	struct cal_view *view,
	int kind,
	double x,
	double y,
	uint64_t now_us)
{
	const struct cal_cell *cell;

	/* A click: what to do. */
	if (!view->drag_moved && kind == CAL_DRAG_MEMO) {
		cal_view_notice(view, kl_tr("Drag the memo onto a date to keep it there."), now_us);
		return;
	} else if (!view->drag_moved) {
		cal_view_notice(view, kl_tr("Drag the card onto a date to add an event."), now_us);
		return;
	}

	/* The day under the point, among the cells of the frame. */
	cell = view_target(view, x, y);
	if (cell == NULL)
		return;

	/* The memo kept there, or an event added. */
	if (kind == CAL_DRAG_MEMO)
		view_memo_drop(view, &cell->date, now_us);
	else
		view_drop(view, view_kind_lists[kind], &cell->date, now_us);
}

/*
 * Finds the cell of the frame drawn that holds a point, a grey day of the
 * months and a column of the week or the day too; NULL when none does.
 */
static const struct cal_cell *
view_target(
	const struct cal_view *view,
	double x,
	double y)
{
	const struct kl_rect *rect;
	size_t i;

	/* Each cell of the frame. */
	for (i = 0; i < view->cell_count; i++) {
		rect = &view->cells[i].rect;
		if (x >= rect->x &&
		    x < rect->x + rect->width &&
		    y >= rect->y &&
		    y < rect->y + rect->height)
			return &view->cells[i];
	}

	/* No cell there. */
	return NULL;
}

/*
 * Records a card that may be dragged onto a date (a kind of event, or the
 * memo) and follows its drag: a press held and moved is a drag, its end
 * is carried out where it is let go.  Returns what the input did to it
 * (KL_HIT_* bits).
 */
static unsigned
view_drag_source(
	struct cal_view *view,
	struct kl_ui *ui,
	uint32_t id,
	int kind,
	const struct kl_rect *rect,
	uint64_t now_us)
{
	double px;
	double py;
	double distance;
	unsigned hit;

	/* Remember this card's bounds for touch drag initiation. */
	if (view->drag_source_count < CAL_DRAG_SOURCES_MAX) {
		view->drag_sources[view->drag_source_count].rect = *rect;
		view->drag_sources[view->drag_source_count].kind = kind;
		view->drag_source_count++;
	}

	/* The card, and a press on it starting a drag (none other under way). */
	hit = kl_ui_hit(ui, id, (uint32_t)kind, rect);
	if (view->touch_drag)
		return hit;

	kl_ui_pointer(ui, &px, &py);
	if ((hit & KL_HIT_ACTIVE) != 0U && view->dragging < 0) {
		view->dragging = kind;
		view->drag_moved = 0;
		view->drag_from_x = px;
		view->drag_from_y = py;
	}

	/* Held and moved far enough from where it was pressed: a drag. */
	distance = fabs(px - view->drag_from_x) + fabs(py - view->drag_from_y);
	if (view->dragging == kind && (hit & KL_HIT_ACTIVE) != 0U && distance > CAL_DRAG_START)
		view->drag_moved = 1;

	/* Let go: carried out where it is. */
	if (view->dragging == kind && (hit & KL_HIT_ACTIVE) == 0U) {
		view_let_go(view, kind, px, py, now_us);
		view->dragging = -1;
	}

	/* What the input did to it. */
	return hit;
}

/*
 * Draws the application's memo from a top edge in the panel: its header
 * (a note, "Memo", and a grip to drag it by onto a date) and its words,
 * which take the keyboard when clicked, in a height.  Returns the edge
 * below it.
 */
static int
view_memo(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int top,
	int height,
	uint64_t now_us)
{
	struct kl_rect header;
	struct kl_rect text;
	unsigned changes;
	unsigned hit;
	int error;
	int i;
	const char *hint;
	int hint_x;
	int hint_end;

	/* The header, which drags the memo: a note, the title, the grip and a word of what to do. */
	header.x = area->x + 14;
	header.y = top;
	header.width = area->width - 28;
	header.height = CAL_MEMO_HEADER;
	hit = view_drag_source(view, ui, CAL_ID_MEMO_GRIP, CAL_DRAG_MEMO, &header, now_us);
	if ((hit & (KL_HIT_HOT | KL_HIT_ACTIVE)) != 0U)
		kl_canvas_round(style->canvas, (float)header.x, (float)header.y, (float)header.width, (float)header.height, 8.0f, style->theme->hover);
	view_note_icon(style->canvas, (float)header.x + 6.0f, (float)header.y + 6.0f, 18.0f);
	cal_label_draw(style, header.x + 32, header.y + 20, kl_tr("Memo"), 15U, 1, style->theme->text);
	hint = kl_tr("Drag to a date");
	hint_x = header.x + header.width - 112;
	hint_end = header.x + header.width - 20 - kl_text_width(style->text, hint, strlen(hint), 11U, 0);

	/* A longer hint ends before the handle. */
	if (hint_x > hint_end)
		hint_x = hint_end;
	cal_label_draw(style, hint_x, header.y + 19, hint, 11U, 0, style->theme->text_secondary);
	for (i = 0; i < 6; i++)
		kl_canvas_circle(style->canvas, (float)(header.x + header.width - 14 + (i % 2) * 5), (float)(header.y + 10 + (i / 2) * 5), 1.4f, style->theme->text_faint);

	/* The words, in libkeiland's text area (an input method's text too, ws090-p022). */
	text.x = area->x + 14;
	text.y = top + CAL_MEMO_HEADER + 4;
	text.width = area->width - 28;
	text.height = height;
	changes = kl_text_area(ui, style, CAL_ID_MEMO_TEXT, &text, &view->memo, kl_tr("Write a memo..."));

	/* A change is kept at once (one small file). */
	if ((changes & KL_FIELD_CHANGED) != 0U) {
		error = cal_store_set_memo(view->memo.text);
		if (error != 0)
			cal_log("MEMO save-failed error=%d", error);
	}

	/* The edge below it. */
	return text.y + text.height;
}

/*
 * Draws the day chosen on a card: its small desk calendar in 3D (its page
 * turning when the day changes), its date, and its events and memos (a
 * memo's words in full).
 */
static void
view_chosen_day(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *card,
	uint64_t now_us)
{
	struct view_entry entries[CAL_DAY_EVENTS];
	struct kl_rect desk;
	struct kl_rect row;
	unsigned hit;
	int top;
	char line[160];
	size_t count;
	size_t i;
	int weekday;
	int room;
	int y;
	char number[24];
	char year[24];

	/* The card, a faint veil. */
	kl_canvas_round(style->canvas, (float)card->x, (float)card->y, (float)card->width, (float)card->height, 14.0f, KL_RGBA(style->theme->accent, 14));

	/* The small desk calendar at the left of its header. */
	desk.x = card->x + 6;
	desk.y = card->y + 4;
	desk.width = CAL_DAY_DESK_WIDTH;
	desk.height = CAL_DAY_DESK_HEIGHT;
	view_desk(view, style, &desk, now_us);

	/* The day's date and how many things it holds. */
	weekday = cal_weekday(&view->selected);
	count = view_day(view, &view->selected, entries, CAL_DAY_EVENTS);
	(void)kl_text_draw_fit(style->text, style->canvas, card->x + 90, card->y + 34, cal_weekday_label(weekday), 15U, 1, card->width - 100, style->theme->text);
	(void)snprintf(number, sizeof(number), "%d", view->selected.day);
	(void)snprintf(year, sizeof(year), "%d", view->selected.year);
	(void)kl_tr_format(line, sizeof(line), kl_trc("date", "{1} {2}, {3}"), cal_month_label(view->selected.month), number, year, NULL);
	(void)kl_text_draw_fit(style->text, style->canvas, card->x + 90, card->y + 54, line, 12U, 0, card->width - 100, style->theme->text_secondary);
	(void)snprintf(number, sizeof(number), "%zu", count);
	(void)kl_tr_format(line, sizeof(line), kl_trn("{1} item", "{1} items", (unsigned long)count), number, NULL);
	(void)kl_text_draw_fit(style->text, style->canvas, card->x + 90, card->y + 72, line, 11U, 0, card->width - 100, style->theme->text_faint);

	/* Its items under the header, as far as the card goes. */
	kl_canvas_clip_push(style->canvas, card);
	y = card->y + CAL_DAY_DESK_HEIGHT + 14;
	for (i = 0; i < count && y < card->y + card->height; i++) {
		/* A memo: its note and its words in full. */
		top = y;
		if (entries[i].memo != NULL) {
			view_note_icon(style->canvas, (float)card->x + 12.0f, (float)y - 12.0f, 14.0f);
			y += view_words(style, entries[i].memo, card->x + 32, y - 15, card->width - 44, 12U, style->theme->text, 1) + 4;
		} else {
			/* An event: an edge round an invitation not answered, its calendar's dot, its mark, its time and its title. */
			if ((entries[i].marks & CAL_TURN_ASKED) != 0U)
				kl_canvas_round_border(style->canvas, (float)card->x + 6.0f, (float)y - 15.0f, (float)card->width - 12.0f, 19.0f, 6.0f, 1.0f, entries[i].color);
			kl_canvas_circle(style->canvas, (float)card->x + 18.0f, (float)y - 4.0f, 4.0f, entries[i].color);
			room = view_marks(style, &entries[i], card->x + card->width - 12, y - 4);
			if (entries[i].time[0] != '\0')
				(void)snprintf(line, sizeof(line), "%s  %s", entries[i].time, entries[i].title);
			else if (entries[i].all_day && !entries[i].continued)
				(void)kl_tr_format(line, sizeof(line), kl_tr("All day  {1}"), entries[i].title, NULL);
			else
				(void)snprintf(line, sizeof(line), "%s", entries[i].title);
			(void)kl_text_draw_fit(style->text, style->canvas, card->x + 32, y, line, 12U, 0, card->width - 44 - room, style->theme->text);
			y += 20;
		}

		/* The row opens the item in the editor. */
		row.x = card->x + 6;
		row.y = top - 16;
		row.width = card->width - 12;
		row.height = y - top;
		hit = kl_ui_hit(ui, CAL_ID_DAY_ITEM, (uint32_t)i, &row);
		if ((hit & KL_HIT_CLICKED) != 0U)
			view_open(view, &entries[i], &view->selected, now_us);
	}

	/* The clip goes; a day with nothing says so. */
	kl_canvas_clip_pop(style->canvas);
	if (count == 0U)
		cal_label_draw(style, card->x + 14, card->y + CAL_DAY_DESK_HEIGHT + 14, kl_tr("Nothing on this day."), 12U, 0, style->theme->text_faint);
}

/*
 * Keeps the application's memo on a day (while the program runs): its
 * first line its title; the cell sinks a moment and the day is chosen.
 */
static void
view_memo_drop(
	struct cal_view *view,
	const struct cal_date *date,
	uint64_t now_us)
{
	char message[256];
	int error;
	char number[24];

	/* An empty memo keeps nothing. */
	if (view->memo.length == 0U) {
		cal_view_notice(view, kl_tr("Write something in the memo first."), now_us);
		return;
	}

	/* A copy of the memo kept on the day (its first line its title). */
	error = cal_store_add_memo(date, view->memo.text);
	if (error != 0) {
		cal_view_notice(view, kl_tr("The memo could not be kept."), now_us);
		return;
	}

	/* The log the tests read. */
	cal_log("MEMO date=%04d-%02d-%02d length=%zu", date->year, date->month, date->day, view->memo.length);

	/* The cell sinks (not with the motion reduced). */
	if (!view->reduce_motion) {
		view->sinking = 1;
		view->sink_us = now_us;
		view->sink_date = *date;
	}

	/* The day chosen, and a word of what was kept. */
	cal_view_select(view, date, now_us);
	(void)snprintf(number, sizeof(number), "%d", date->day);
	(void)kl_tr_format(message, sizeof(message), kl_tr("Kept the memo on {1} {2}."), cal_month_label(date->month), number, NULL);
	cal_view_notice(view, message, now_us);
}

/*
 * Draws a note in a square box of a size at (x, y): an amber sheet with
 * its corner folded and two lines.
 */
static void
view_note_icon(
	struct kl_canvas *canvas,
	float x,
	float y,
	float size)
{
	float fold[6];

	/* The sheet, its folded corner and its lines. */
	kl_canvas_round(canvas, x, y, size, size, size * 0.18f, CAL_COLOR_MEMO);
	fold[0] = x + size * 0.62f;
	fold[1] = y + size;
	fold[2] = x + size;
	fold[3] = y + size * 0.62f;
	fold[4] = x + size * 0.62f;
	fold[5] = y + size * 0.62f;
	kl_canvas_polygon(canvas, fold, 3, KL_RGB(0xfcd34d));
	kl_canvas_line(canvas, x + size * 0.22f, y + size * 0.32f, x + size * 0.78f, y + size * 0.32f, size * 0.09f, KL_RGBA(0xffffff, 230));
	kl_canvas_line(canvas, x + size * 0.22f, y + size * 0.52f, x + size * 0.52f, y + size * 0.52f, size * 0.09f, KL_RGBA(0xffffff, 230));
}

/*
 * Lays out (and draws, when asked) words in a width: each line of the
 * text broken into pieces that fit.  Returns the height they take, or
 * with draw -1 the width of their last piece (where a caret goes).
 */
static int
view_words(
	const struct kl_style *style,
	const char *text,
	int x,
	int y,
	int width,
	unsigned pixels,
	kl_color color,
	int draw)
{
	struct kl_text_line metrics;
	size_t length;
	size_t end;
	size_t shown;
	size_t at;
	int line_height;
	int height;
	int last;

	/* The line's height. */
	kl_text_metrics(style->text, pixels, &metrics);
	line_height = metrics.height + 4;
	height = 0;
	last = 0;
	at = 0;
	length = strlen(text);

	/* Each line of the text (a line break ends one; an empty one is a gap). */
	while (at <= length && height < 4000) {
		/* Where the text's line ends. */
		end = at;
		while (end < length && text[end] != '\n')
			end++;

		/* Its pieces that fit the width (an empty line is one empty piece). */
		do {
			/* One piece: what fits the width, of what is left of the line. */
			shown = end - at;
			if (shown > 0U)
				shown = kl_text_break(style->text, text + at, pixels, 0, width);

			/* No further than the line's end, and a byte at least while some is left. */
			if (shown > end - at)
				shown = end - at;
			else if (shown == 0U && end > at)
				shown = 1;

			/* Drawn on its line. */
			if (draw == 1)
				(void)kl_text_draw(style->text, style->canvas, x, y + height + metrics.ascent, text + at, shown, pixels, 0, color);
			last = kl_text_width(style->text, text + at, shown, pixels, 0);
			height += line_height;
			at += shown;
		} while (at < end);

		/* Past the line break. */
		at = end + 1U;
	}

	/* The width of the last piece, for a caret. */
	if (draw == -1)
		return last;

	/* The height. */
	return height;
}

/*
 * Draws the kind being dragged at the pointer: its icon and name on a
 * small card, a little see-through.
 */
static void
view_ghost(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style)
{
	double px;
	double py;
	float x;
	float y;

	/* Only a drag that has moved. */
	if (view->dragging < 0 || !view->drag_moved)
		return;

	/* The card under the pointer's or touch's corner. */
	if (view->touch_drag) {
		px = view->drag_x;
		py = view->drag_y;
	} else {
		kl_ui_pointer(ui, &px, &py);
	}
	x = (float)px - 20.0f;
	y = (float)py - 20.0f;
	kl_canvas_shadow(style->canvas, x, y + 3.0f, 132.0f, 44.0f, 12.0f, 10.0f, style->theme->shadow);
	kl_canvas_round(style->canvas, x, y, 132.0f, 44.0f, 12.0f, kl_theme_choose(KL_RGBA(0xffffff, 230), KL_RGBA(0x2a2f38, 230)));

	/* The memo: its note and "Memo". */
	if (view->dragging == CAL_DRAG_MEMO) {
		view_note_icon(style->canvas, x + 10.0f, y + 10.0f, 24.0f);
		cal_label_draw(style, (int)x + 46, (int)y + 27, kl_tr("Memo"), 13U, 1, style->theme->text);
		return;
	}

	/* A kind: its icon and its name. */
	kl_canvas_image(style->canvas, &view->icons[view->dragging], x + 4.0f, y + 4.0f, 36.0f, 36.0f, 0.0f, 1.0f);
	(void)kl_text_draw_fit(style->text, style->canvas, (int)x + 46, (int)y + 27, kl_tr(view_kinds[view->dragging]), 13U, 1, 82, style->theme->text);
}

/*
 * Lists the items of a day, the events of hidden calendars left out: the
 * events all day first, then by their start, then the memos kept there.
 * Returns how many.
 */
static size_t
view_day(
	const struct cal_view *view,
	const struct cal_date *date,
	struct view_entry *entries,
	size_t size)
{
	struct cal_turn turns[CAL_DAY_EVENTS];
	const struct cal_picture *picture;
	const struct cal_calendar *calendars;
	struct view_entry *entry;
	size_t calendar_count;
	size_t count;
	size_t i;

	/* The newest picture of what is shown, holding this day. */
	view_model_show(view);
	cal_model_range(date, date);
	picture = cal_model_take();
	if (size > CAL_DAY_EVENTS)
		size = CAL_DAY_EVENTS;
	count = cal_picture_day(picture, date, turns, size, NULL);
	calendars = cal_picture_calendars(picture, &calendar_count);

	/* Each turn as an entry; a turn's time is shown on its first day alone. */
	for (i = 0; i < count; i++) {
		entry = &entries[i];
		memset(entry, 0, sizeof(*entry));
		entry->title = turns[i].title;
		entry->account = turns[i].calendar >= CAL_LOCAL_MAX;
		entry->list = CAL_WORK;
		if (!entry->account) {
			entry->list = turns[i].calendar;
			entry->color = cal_list_color(entry->list);
		}
		if (turns[i].calendar < calendar_count && calendars[turns[i].calendar].key[0] != '\0')
			entry->color = calendars[turns[i].calendar].color;
		entry->index = turns[i].item;
		entry->memo = turns[i].memo;
		entry->all_day = turns[i].all_day;
		entry->start = turns[i].start;
		entry->end = turns[i].end;
		entry->marks = turns[i].marks;
		entry->first = turns[i].first;
		entry->last = turns[i].last;
		(void)snprintf(entry->name, sizeof(entry->name), "%s", turns[i].name);
		entry->continued = !cal_same_day(&turns[i].first, date);
		if (entry->memo == NULL && !entry->all_day && !entry->continued)
			(void)snprintf(entry->time, sizeof(entry->time), "%02d:%02d", entry->start / 60, entry->start % 60);
	}

	/* The number found. */
	return count;
}

/*
 * Draws the mark of a turn whose change could not be made ("!") or waits (a
 * dot of its color) at the end of a title's room, and tells how much of the
 * room the mark takes.
 */
static int
view_marks(
	const struct kl_style *style,
	const struct view_entry *entry,
	int right,
	int middle)
{
	if ((entry->marks & CAL_TURN_REFUSED) != 0U) {
		(void)kl_text_draw(style->text, style->canvas, right - 7, middle + 4, "!", 1U, 12U, 1, style->theme->danger);
		return VIEW_MARK_ROOM;
	}
	if ((entry->marks & CAL_TURN_WAITING) != 0U) {
		kl_canvas_circle(style->canvas, (float)right - 4.0f, (float)middle, 3.0f, entry->color);
		return VIEW_MARK_ROOM;
	}

	return 0;
}

/*
 * Tells the model which calendars the sidebar shows.
 */
static void
view_model_show(
	const struct cal_view *view)
{
	unsigned lists[CAL_LOCAL_MAX];
	char key[CAL_KEY_ROOM];
	size_t count;
	size_t at;

	count = cal_lists_sorted(lists);
	for (at = 0; at < count; at++) {
		(void)snprintf(key, sizeof(key), "local/%s", cal_list_name(lists[at]));
		cal_model_show(key, (view->hidden & ((uint64_t)1 << lists[at])) == 0U);
	}
}

/*
 * Chooses a day: the desk calendar turns to it.
 */
void
cal_view_select(
	struct cal_view *view,
	const struct cal_date *date,
	uint64_t now_us)
{
	/* The day, and the page. */
	view->selected = *date;
	cal_log("SELECT date=%04d-%02d-%02d", date->year, date->month, date->day);
	view_show(view, date, now_us);
}

/*
 * Lists the parts a click that chose another day changed, to be drawn
 * again in the same frame: the cell of the day chosen before (its ring),
 * when the frame drew it, and the card of the day chosen (its date, its
 * items and the desk calendar), when the frame drew it.
 */
static void
view_redraw_day(
	struct cal_view *view,
	const struct cal_date *before)
{
	size_t index;
	int same;

	/* The cell of the day chosen before. */
	view->redraw_count = 0;
	for (index = 0; index < view->cell_count; index++) {
		if (!view->cells[index].inside)
			continue;
		same = cal_same_day(&view->cells[index].date, before);
		if (same) {
			view->redraw[view->redraw_count] = view->cells[index].rect;
			view->redraw_count++;
			break;
		}
	}

	/* The card of the day chosen. */
	if (view->day_card.width > 0 && view->day_card.height > 0) {
		view->redraw[view->redraw_count] = view->day_card;
		view->redraw_count++;
	}
}

/*
 * Turns the desk calendar's page to a day: at once when the motion is
 * reduced, else over the top (a page still turning ends first).
 */
static void
view_show(
	struct cal_view *view,
	const struct cal_date *date,
	uint64_t now_us)
{
	int same;

	/* A page still turning ends where it was going. */
	if (view->flipping) {
		view->flipping = 0;
		view->shown = view->flip_to;
	}

	/* The day shown already. */
	same = cal_same_day(&view->shown, date);
	if (same)
		return;

	/* With the motion reduced, at once. */
	cal_log("FLIP from=%04d-%02d-%02d to=%04d-%02d-%02d reduced=%d",
		view->shown.year,
		view->shown.month,
		view->shown.day,
		date->year,
		date->month,
		date->day,
		view->reduce_motion);
	if (view->reduce_motion) {
		view->shown = *date;
		return;
	}

	/* The page turns from now. */
	view->flipping = 1;
	view->flip_us = now_us;
	view->flip_to = *date;
}

/*
 * Keeps a kind of event dropped on a day: an event of the whole day of its
 * calendar, with the title of a new one (and the hour from 9 for when the
 * whole day is turned off), opened in the editor; a drag by the mouse
 * gives the title the keyboard.  A grey day of another month whose own
 * cell is not in view brings that month into view.
 */
static void
view_drop(
	struct cal_view *view,
	unsigned list,
	const struct cal_date *date,
	uint64_t now_us)
{
	struct cal_item item;
	size_t i;
	long kept;
	int seen;
	int same;
	int error;

	/* The log the tests read. */
	cal_log("DROP list=%s date=%04d-%02d-%02d", cal_list_log(list), date->year, date->month, date->day);

	/* The new event: all day, its title by its calendar. */
	memset(&item, 0, sizeof(item));
	item.list = list;
	item.date = *date;
	item.all_day = 1;
	item.start = CAL_NEW_START;
	item.end = CAL_NEW_END;
	(void)snprintf(item.title, sizeof(item.title), "%s", editor_title(list));

	/* Whether a cell of the day itself is drawn (a grey day's own month may not be). */
	seen = 0;
	for (i = 0; i < view->cell_count; i++) {
		same = cal_same_day(&view->cells[i].date, &item.date);
		if (same && view->cells[i].inside)
			seen = 1;
	}

	/* Its month brought into view when it is not. */
	if (!seen)
		cal_view_reveal(view, &item.date);

	/* Kept and opened; a failure opens it unsaved. */
	error = view_add(view, &item, now_us, &kept);
	if (error != 0)
		return;

	/* Typed over at once after a drag of the mouse; a finger keeps the keyboard down. */
	if (!view->touch_drag)
		view->edit_focus = CAL_ID_EDIT_TITLE;
}

/*
 * Keeps a new event made by a drop and shows it: its calendar brought back
 * if hidden, its day's cell sinking a moment, its day chosen and the event
 * opened in the editor, with a notice.  Returns 0 with its index in *kept,
 * or an errno value with the editor open on it unsaved.
 */
static int
view_add(
	struct cal_view *view,
	const struct cal_item *item,
	uint64_t now_us,
	long *kept)
{
	char message[256];
	int error;
	char number[24];

	/* Kept at once. */
	error = cal_store_save_event(-1L, item, kept);
	cal_log("EVENT added index=%ld list=%s date=%04d-%02d-%02d all_day=%d start=%d end=%d error=%d", *kept, cal_list_log(item->list), item->date.year, item->date.month, item->date.day, item->all_day, item->start, item->end, error);
	if (error != 0) {
		cal_view_select(view, &item->date, now_us);
		editor_unsaved(view, item);
		cal_log("EDIT new list=%s", cal_list_log(item->list));
		cal_view_notice(view, kl_tr("The event could not be kept."), now_us);
		return error;
	}

	/* A hidden calendar is shown again: what was made must be seen. */
	view_unhide(view, item->list);

	/* The cell sinks (not with the motion reduced). */
	if (!view->reduce_motion) {
		view->sinking = 1;
		view->sink_us = now_us;
		view->sink_date = item->date;
	}

	/* The day chosen, the event in the editor, and a word of it. */
	cal_view_select(view, &item->date, now_us);
	editor_open(view, *kept, NULL, now_us);
	(void)snprintf(number, sizeof(number), "%d", item->date.day);
	(void)kl_tr_format(message, sizeof(message), kl_tr("Added to {1} {2}."), cal_month_label(item->date.month), number, NULL);
	cal_view_notice(view, message, now_us);

	/* Succeeded: the event is kept and open. */
	return 0;
}

/*
 * Brings the month of a day into view: a glide within the months shown;
 * beyond them the months are moved around it, without a glide.  The week
 * and the day keep it for when the months are drawn next.
 */
void
cal_view_reveal(
	struct cal_view *view,
	const struct cal_date *date)
{
	int index;

	/* Among the months of the scroll. */
	index = cal_month_index(&view->first_month, date);
	if (index >= 0 && index < CAL_MONTHS) {
		view->scroll_to = index + 1;
		view->scroll_glide = 1;
		return;
	}

	/* The months moved around it. */
	view->first_month = *date;
	view->first_month.day = 1;
	cal_add_months(&view->first_month, -(CAL_MONTHS / 2));
	view->scroll_to = CAL_MONTHS / 2 + 1;
	view->scroll_glide = 0;
}

/*
 * Opens a pressed item in the editor; an account's event is asked of the
 * window, which has it, and its day is chosen meanwhile.
 */
static void
view_open(
	struct cal_view *view,
	const struct view_entry *entry,
	const struct cal_date *date,
	uint64_t now_us)
{
	if (!entry->account) {
		editor_open(view, entry->index, entry, now_us);
		return;
	}
	cal_view_select(view, date, now_us);
	view->open_asked = 1;
	view->open_item = (size_t)entry->index;
	view->open_marks = entry->marks;
	(void)snprintf(view->open_name, sizeof(view->open_name), "%s", entry->name);
}

/*
 * Starts a new event on a day clicked or tapped where it has no item (the
 * months, the week or the day): the day is chosen, and the editor opens on
 * the new event, not kept yet, of the first calendar shown (Work when all
 * are hidden).
 */
static void
view_blank(
	struct cal_view *view,
	const struct cal_date *date,
	uint64_t now_us)
{
	unsigned list;

	/* The log the tests read. */
	cal_log("BLANK date=%04d-%02d-%02d mode=%s", date->year, date->month, date->day, view_segments[view->mode]);

	/* The first calendar shown. */
	list = view_first_list(view);

	/* The day chosen (the same week or day stays in view). */
	cal_view_select(view, date, now_us);

	/* The new event in the editor. */
	editor_new(view, list, date);
}

/* Reports the calendar a new event takes: the first shown (Work when all are hidden). */
static unsigned
view_first_list(
	const struct cal_view *view)
{
	unsigned lists[CAL_LOCAL_MAX];
	size_t count;
	size_t at;

	/* The first calendar shown. */
	count = cal_lists_sorted(lists);
	for (at = 0; at < count; at++) {
		if ((view->hidden & ((uint64_t)1 << lists[at])) == 0U)
			return lists[at];
	}

	/* All hidden. */
	return CAL_WORK;
}

/* Reports whether a point is on the editor's card over the months. */
static int
view_under_card(
	const struct cal_view *view,
	double x,
	double y)
{
	const struct kl_rect *card;

	/* No card. */
	card = &view->edit_card;
	if (card->width <= 0)
		return 0;

	/* Outside it. */
	if (x < card->x || x >= card->x + card->width)
		return 0;
	if (y < card->y || y >= card->y + card->height)
		return 0;

	/* On it. */
	return 1;
}

/* Finds the cell a text dropped at a point goes to; NULL for none, or one under the editor's card. */
static const struct cal_cell *
view_text_target(
	const struct cal_view *view,
	double x,
	double y)
{
	int under;

	/* The card hides what is under it. */
	under = view_under_card(view, x, y);
	if (under)
		return NULL;

	/* The cell there. */
	return view_target(view, x, y);
}

/*
 * Draws the week of the day chosen (seven columns, the items of each day
 * under its name) or the day chosen (its items with their times), in the
 * months' place; an item opens in the editor.
 */
static void
view_list(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct view_entry entries[CAL_DAY_EVENTS];
	struct cal_date day;
	struct kl_rect column;
	struct kl_rect blank;
	struct kl_rect row;
	char line[192];
	kl_color ink;
	unsigned hit;
	size_t count;
	size_t i;
	int today;
	int days;
	int weekday;
	int width;
	int room;
	int d;
	int y;
	char number[24];

	/* The days shown: the week of the day chosen from its Sunday, or the day. */
	day = view->selected;
	days = 1;
	if (view->mode == CAL_MODE_WEEK) {
		weekday = cal_weekday(&day);
		cal_add_days(&day, -weekday);
		days = 7;
	}

	/* A column for each. */
	width = area->width / days;

	/* Each day's column. */
	for (d = 0; d < days; d++) {
		column.x = area->x + d * width;
		column.y = area->y;
		column.width = width;
		column.height = area->height;

		/* Its name and date, today in the accent. */
		(void)snprintf(number, sizeof(number), "%d", day.day);
		(void)kl_tr_format(line, sizeof(line), kl_trc("weekday and day", "{1} {2}"), cal_weekday_label(cal_weekday(&day)), number, NULL);
		if (days == 1)
			(void)kl_tr_format(line, sizeof(line), kl_trc("weekday, month and day", "{1}, {2} {3}"), cal_weekday_label(cal_weekday(&day)), cal_month_label(day.month), number, NULL);
		ink = style->theme->text;
		today = cal_same_day(&day, &view->today);
		if (today)
			ink = style->theme->accent;
		(void)kl_text_draw_fit(style->text, style->canvas, column.x + 10, column.y + 24, line, 13U, 1, column.width - 16, ink);
		if (d > 0) {
			row.x = column.x;
			row.y = column.y + 8;
			row.width = 1;
			row.height = column.height - 16;
			kl_canvas_fill(style->canvas, &row, style->theme->row_separator);
		}

		/*
		 * Under its name, where it has no item, a click or tap starts a new
		 * event of the day (the items' rows, recorded after, take theirs);
		 * the list has no hours, so the new event is from 9.
		 */
		blank = column;
		blank.y = column.y + 34;
		blank.height = column.height - 34;
		hit = kl_ui_hit(ui, CAL_ID_DAY_BLANK, (uint32_t)(day.year * 10000 + day.month * 100 + day.day), &blank);
		if ((hit & KL_HIT_CLICKED) != 0U && (hit & KL_HIT_DOUBLE) == 0U)
			view_blank(view, &day, now_us);

		/* Its items: the calendar's color, the time, the title (a memo's note). */
		count = view_day(view, &day, entries, CAL_DAY_EVENTS);
		y = column.y + 40;
		for (i = 0; i < count && y + 30 < column.y + column.height; i++) {
			row.x = column.x + 6;
			row.y = y;
			row.width = column.width - 12;
			row.height = 30;
			hit = kl_ui_hit(ui, CAL_ID_LIST_ITEM, (uint32_t)(d * CAL_DAY_EVENTS + i), &row);
			if ((hit & KL_HIT_CLICKED) != 0U)
				view_open(view, &entries[i], &day, now_us);
			if (entries[i].memo != NULL) {
				kl_canvas_round(style->canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 8.0f, CAL_COLOR_SURFACE);
				view_note_icon(style->canvas, (float)row.x + 4.0f, (float)row.y + 7.0f, 16.0f);
				(void)snprintf(line, sizeof(line), "%s", entries[i].title);
			} else {
				if ((entries[i].marks & CAL_TURN_ASKED) != 0U)
					kl_canvas_round_border(style->canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 8.0f, 1.0f, entries[i].color);
				else
					kl_canvas_round(style->canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 8.0f, KL_RGBA(entries[i].color, 48));
				kl_canvas_circle(style->canvas, (float)row.x + 12.0f, (float)row.y + 15.0f, 4.0f, entries[i].color);
				if (entries[i].time[0] != '\0')
					(void)snprintf(line, sizeof(line), "%s %s", entries[i].time, entries[i].title);
				else
					(void)snprintf(line, sizeof(line), "%s", entries[i].title);
			}

			/* Its mark, its line, and the next row under it. */
			room = view_marks(style, &entries[i], row.x + row.width - 6, row.y + 15);
			(void)kl_text_draw_fit(style->text, style->canvas, row.x + 24, row.y + 20, line, 12U, 0, row.width - 30 - room, style->theme->text);
			y += 34;
		}

		/* A day without items. */
		if (count == 0U && days == 1)
			cal_label_draw(style, column.x + 10, column.y + 60, kl_tr("Nothing on this day."), 12U, 0, style->theme->text_faint);

		/* The whole column takes a drop (the list has no hours). */
		if (view->cell_count < CAL_CELLS_MAX) {
			view->cells[view->cell_count].rect = column;
			view->cells[view->cell_count].date = day;
			view->cells[view->cell_count].inside = 1;
			view->cell_count++;
		}

		/* A drag's target over it, then the next day. */
		view_target_mark(view, ui, style, &column);
		cal_add_days(&day, 1);
	}
}

/*
 * Shows a notice for a while.
 */
void
cal_view_notice(
	struct cal_view *view,
	const char *message,
	uint64_t now_us)
{
	/* The words and until when. */
	(void)snprintf(view->notice, sizeof(view->notice), "%s", message);
	view->notice_until = now_us + CAL_NOTICE_US;
}

/*
 * Reports where a month's block starts in the months' content (the end of
 * the last one for CAL_MONTHS).
 */
static int
view_month_top(
	const struct cal_view *view,
	int index,
	int cell_height)
{
	struct cal_date first;
	int top;
	int i;

	/* The blocks before it. */
	top = 0;
	for (i = 0; i < index && i < CAL_MONTHS; i++)
		top += CAL_HEADING + view_month_rows(view, i, &first) * cell_height;

	/* Its top. */
	return top;
}

/*
 * Reports how many weeks a month of the scroll spans, and its first day.
 */
static int
view_month_rows(
	const struct cal_view *view,
	int index,
	struct cal_date *first)
{
	int lead;
	int length;

	/* The month's 1st, the days before it in its first week, and its length. */
	*first = view->first_month;
	cal_add_months(first, index);
	lead = cal_weekday(first);
	length = cal_days_in_month(first->year, first->month);

	/* The weeks. */
	return (lead + length + 6) / 7;
}

/*
 * Reports a cell's height: six weeks and a heading fill the months' band,
 * not under CAL_CELL_MIN.  A line under the days' names (noted) takes its
 * height from the band but not from the cells, so that the months do not
 * jump when it comes and goes.
 */
static int
view_cell_height(
	const struct kl_rect *grid,
	int noted)
{
	int height;
	int band;

	/* The band as without the line. */
	band = grid->height;
	if (noted)
		band += CAL_NOTE;

	/* A sixth of the band below a heading. */
	height = (band - CAL_HEADING) / 6;
	if (height < CAL_CELL_MIN)
		height = CAL_CELL_MIN;

	/* The height. */
	return height;
}

/*
 * Draws a line of text centred on a point across.
 */
static void
view_centred(
	const struct kl_style *style,
	int cx,
	int baseline,
	const char *text,
	unsigned pixels,
	int bold,
	kl_color color)
{
	int width;

	/* Half its width to the left. */
	width = kl_text_width(style->text, text, strlen(text), pixels, bold);
	(void)kl_text_draw(style->text, style->canvas, cx - width / 2, baseline, text, strlen(text), pixels, bold, color);
}

/* Draws a line of text centred within a maximum width, clipping with ellipsis when wider. */
static void
view_centred_fit(
	const struct kl_style *style,
	int cx,
	int baseline,
	const char *text,
	unsigned pixels,
	int bold,
	int max_width,
	kl_color color)
{
	int width;

	/* Leaves a line that fits centred at its exact width. */
	width = kl_text_width(style->text, text, strlen(text), pixels, bold);
	if (width <= max_width) {
		(void)kl_text_draw(style->text, style->canvas, cx - width / 2, baseline, text, strlen(text), pixels, bold, color);
		return;
	}

	/* Clips wider text with an ellipsis so it stays within the card. */
	if (max_width > 0)
		(void)kl_text_draw_fit(style->text, style->canvas, cx - max_width / 2, baseline, text, pixels, bold, max_width, color);
}

/*
 * Reports an ease in and out (a smooth step) of a time from 0 to 1.
 */
static float
view_ease(
	float t)
{
	/* Within 0 and 1. */
	if (t <= 0.0f)
		return 0.0f;
	if (t >= 1.0f)
		return 1.0f;

	/* The cubic's value. */
	return t * t * (3.0f - 2.0f * t);
}

/*
 * Starts a touch drag if (x, y) is over a drag-source card (event kind or
 * memo). Returns 1 if captured, 0 otherwise.
 */
int
cal_view_drag_begin(
	struct cal_view *view,
	double x,
	double y)
{
	const struct kl_rect *rect;
	size_t i;

	if (view->dragging >= 0)
		return 0;

	for (i = 0; i < view->drag_source_count; i++) {
		rect = &view->drag_sources[i].rect;
		if (x >= rect->x &&
		    x < rect->x + rect->width &&
		    y >= rect->y &&
		    y < rect->y + rect->height) {
			view->dragging = view->drag_sources[i].kind;
			view->drag_moved = 0;
			view->touch_drag = 1;
			view->drag_from_x = x;
			view->drag_from_y = y;
			view->drag_x = x;
			view->drag_y = y;
			return 1;
		}
	}

	return 0;
}

/*
 * Updates an active touch drag position. Returns 1 if the view needs redraw.
 */
int
cal_view_drag_move(
	struct cal_view *view,
	double x,
	double y)
{
	double distance;

	if (!view->touch_drag || view->dragging < 0)
		return 0;

	view->drag_x = x;
	view->drag_y = y;
	distance = fabs(x - view->drag_from_x) + fabs(y - view->drag_from_y);
	if (distance > CAL_DRAG_START)
		view->drag_moved = 1;

	return view->drag_moved;
}

/*
 * Ends an active touch drag (or cancels it when cancel != 0).
 */
int
cal_view_drag_end(
	struct cal_view *view,
	double x,
	double y,
	uint64_t now_us,
	int cancel)
{
	int kind;

	if (!view->touch_drag || view->dragging < 0)
		return 0;

	kind = view->dragging;
	if (!cancel)
		view_let_go(view, kind, x, y, now_us);

	view->dragging = -1;
	view->drag_moved = 0;
	view->touch_drag = 0;
	return 1;
}

/*
 * Follows a text dragged over the window to a point: the window takes it
 * (CAL_TEXT_TAKEN) unless the editor holds changes, and CAL_TEXT_REDRAW
 * when what the frame shows of the drag changed.
 */
unsigned
cal_view_text_over(
	struct cal_view *view,
	double x,
	double y)
{
	const struct cal_cell *before;
	const struct cal_cell *now;
	int was;

	/* An editor with changes keeps the window: nothing is taken. */
	was = view->text_over;
	if (view->editing && view->edit_changed) {
		view->text_over = 0;
		if (was)
			return CAL_TEXT_REDRAW;

		/* Nothing shows of it. */
		return 0U;
	}

	/* The day under it, before and now. */
	before = NULL;
	if (was)
		before = view_text_target(view, view->text_x, view->text_y);
	view->text_over = 1;
	view->text_x = x;
	view->text_y = y;
	now = view_text_target(view, x, y);

	/* Another mark or words than the last frame's. */
	if (!was || before != now)
		return CAL_TEXT_TAKEN | CAL_TEXT_REDRAW;

	/* Taken, as before. */
	return CAL_TEXT_TAKEN;
}

/* Forgets a text dragged over the window: it left, or is not taken. */
void
cal_view_text_leave(
	struct cal_view *view)
{
	/* No mark and no words of it. */
	view->text_over = 0;
}

/*
 * Makes an event of a text dropped where it was last followed: on a day of
 * the frame, that day's, else the day the text names, with the time it
 * names.  The event is kept at once and opened in the editor; with no day
 * to be found it opens on today, unsaved.  Returns 1 when the text is taken
 * (kept, or open in the editor), 0 when not.
 */
int
cal_view_text_drop(
	struct cal_view *view,
	const char *text,
	size_t length,
	const struct cal_date *today,
	int day_first,
	uint64_t now_us)
{
	const struct cal_cell *cell;
	struct cal_text_when when;
	struct cal_item item;
	struct cal_date date;
	char clean[CAL_TEXT_MAX];
	char room[TYPED_LOG_ROOM];
	long kept;
	size_t i;
	int over;
	int dated;
	int seen;
	int same;
	int cut;
	int error;

	/* Where it was dropped; the mark and the words of the drag go (no leave follows a drop). */
	over = view->text_over;
	cell = NULL;
	if (over)
		cell = view_text_target(view, view->text_x, view->text_y);
	view->text_over = 0;

	/* Nothing to drop it on, or an editor with changes. */
	if (!over || (view->editing && view->edit_changed))
		return 0;

	/* The text to keep, its title, and the day and times it names. */
	(void)cal_text_clean(clean, sizeof(clean), text, length, &cut);
	memset(&item, 0, sizeof(item));
	cal_text_title(item.title, sizeof(item.title), clean);
	if (item.title[0] == '\0') {
		cal_view_notice(view, kl_tr("There is no text to add."), now_us);
		return 0;
	}
	error = cal_text_when(clean, today, day_first, &when);
	if (error != 0) {
		cal_view_notice(view, kl_tr("The text could not be read."), now_us);
		return 0;
	}

	/* The day: the one dropped on, else the text's. */
	dated = 1;
	date = *today;
	if (cell != NULL)
		date = cell->date;
	else if (when.has_date)
		date = when.date;
	else
		dated = 0;
	cal_log("DND drop%s cell=%d date=%d time=%d cut=%d", typed_log_bytes(room, length), cell != NULL, when.has_date, when.has_time, cut);

	/* The event: the times named, else the whole day (with the hour from 9 for when that is turned off). */
	item.list = view_first_list(view);
	item.date = date;
	item.all_day = 1;
	item.start = CAL_NEW_START;
	item.end = CAL_NEW_END;
	if (when.has_time) {
		item.all_day = 0;
		item.start = when.start;
		item.end = when.end;
	}
	item.text = clean;

	/* With no day to be found: on today, unsaved, with the date to write. */
	if (!dated) {
		/* A calendar all hidden is shown: what is saved later must be seen. */
		view_unhide(view, item.list);
		cal_view_select(view, &item.date, now_us);
		editor_unsaved(view, &item);
		view->edit_focus = CAL_ID_EDIT_DATE;
		cal_log("EDIT text list=%s", cal_list_log(item.list));
		cal_view_notice(view, kl_tr("No date was found in the text. Set the date and save."), now_us);
		return 1;
	}

	/* Its month brought into view: always for a day the text named, and for one whose own cell is not drawn. */
	seen = 0;
	for (i = 0; i < view->cell_count; i++) {
		same = cal_same_day(&view->cells[i].date, &item.date);
		if (same && view->cells[i].inside)
			seen = 1;
	}
	if (cell == NULL || !seen)
		cal_view_reveal(view, &item.date);

	/* Kept and opened; a failure opens it unsaved. */
	error = view_add(view, &item, now_us, &kept);
	if (error == 0 && cut)
		cal_view_notice(view, kl_tr("The text was too long; its start was kept."), now_us);

	/* Succeeded: the text is in the event. */
	return 1;
}

/* Tells that a text dropped on the window could not be read. */
void
cal_view_text_failed(
	struct cal_view *view,
	uint64_t now_us)
{
	/* The drag is over, and why nothing came of it. */
	view->text_over = 0;
	cal_view_notice(view, kl_tr("The text could not be read."), now_us);
}
